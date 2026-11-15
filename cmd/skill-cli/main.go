package main

import (
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"avatar/pkg/skillhub"
)

func getDefaultSkillsDir() string {
	home, err := os.UserHomeDir()
	if err == nil {
		geminiSkills := filepath.Join(home, ".gemini", "skills")
		return geminiSkills
	}
	return "./skills"
}

func getDefaultRegistryURL() string {
	if u := os.Getenv("SKILL_REGISTRY_URL"); u != "" {
		return u
	}
	return "http://localhost:8088"
}

func printUsage() {
	fmt.Println(`Skill Registry CLI (skill-cli)
Usage:
  skill-cli <command> [arguments]

Commands:
  list                 List locally installed skills (or remote with --remote)
  search <query>       Search remote registry for skills by name or tag
  info <name>          View full details and versions of a skill
  install <name>[@ver] Download, verify SHA256 and install a skill
  publish <dir>        Package and publish a skill folder to registry
  sync                 Check and update all local skills to latest versions

Flags:
  --registry <url>     Registry server URL (default: http://localhost:8088 or $SKILL_REGISTRY_URL)
  --dir <path>         Local skills storage directory (default: ~/.gemini/skills)
  --remote             List skills from remote registry (for 'list' command)
  --tag <tag>          Filter search by tag (for 'search' command)`)
}

func main() {
	if len(os.Args) < 2 {
		printUsage()
		os.Exit(1)
	}

	cmd := os.Args[1]
	args := os.Args[2:]

	fs := flag.NewFlagSet(cmd, flag.ExitOnError)
	registryURL := fs.String("registry", getDefaultRegistryURL(), "Registry server URL")
	skillsDir := fs.String("dir", getDefaultSkillsDir(), "Local skills directory")
	isRemote := fs.Bool("remote", false, "Query remote registry")
	tag := fs.String("tag", "", "Filter by tag")

	// Pre-process arguments so flags can be passed before or after positional args
	var flagArgs []string
	var posArgs []string
	for i := 0; i < len(args); i++ {
		arg := args[i]
		if strings.HasPrefix(arg, "-") {
			flagArgs = append(flagArgs, arg)
			// Check if flag takes a parameter
			cleanFlag := strings.TrimLeft(arg, "-")
			if (cleanFlag == "registry" || cleanFlag == "dir" || cleanFlag == "tag") && !strings.Contains(arg, "=") && i+1 < len(args) {
				i++
				flagArgs = append(flagArgs, args[i])
			}
		} else {
			posArgs = append(posArgs, arg)
		}
	}
	reordered := append(flagArgs, posArgs...)

	if err := fs.Parse(reordered); err != nil {
		fmt.Fprintf(os.Stderr, "Error parsing arguments: %v\n", err)
		os.Exit(1)
	}

	client := skillhub.NewClient(*registryURL)

	switch cmd {
	case "help", "-h", "--help":
		printUsage()

	case "list":
		if *isRemote {
			skills, err := client.ListRemote("", *tag)
			if err != nil {
				fmt.Fprintf(os.Stderr, "Error listing remote skills: %v\n", err)
				os.Exit(1)
			}
			fmt.Printf("🌐 Remote Registry (%s) - %d skills:\n\n", *registryURL, len(skills))
			for _, s := range skills {
				fmt.Printf("• %-20s %-8s %s\n", s.Name, "v"+s.Version, s.Description)
				if len(s.Tags) > 0 {
					fmt.Printf("  Tags: [%s]\n", strings.Join(s.Tags, ", "))
				}
			}
		} else {
			skills, err := client.ListLocal(*skillsDir)
			if err != nil {
				fmt.Fprintf(os.Stderr, "Error listing local skills: %v\n", err)
				os.Exit(1)
			}
			fmt.Printf("📂 Local Skills (%s) - %d skills:\n\n", *skillsDir, len(skills))
			for _, s := range skills {
				fmt.Printf("• %-20s %-8s %s\n", s.Name, "v"+s.Version, s.Description)
			}
		}

	case "search":
		query := ""
		if fs.NArg() > 0 {
			query = fs.Arg(0)
		}
		skills, err := client.ListRemote(query, *tag)
		if err != nil {
			fmt.Fprintf(os.Stderr, "Search failed: %v\n", err)
			os.Exit(1)
		}
		fmt.Printf("🔍 Search results for '%s' (%d found):\n\n", query, len(skills))
		for _, s := range skills {
			fmt.Printf("• %-20s %-8s %s\n", s.Name, "v"+s.Version, s.Description)
			if len(s.Tags) > 0 {
				fmt.Printf("  Tags: [%s]\n", strings.Join(s.Tags, ", "))
			}
		}

	case "info":
		if fs.NArg() < 1 {
			fmt.Fprintln(os.Stderr, "Error: skill name required. Usage: skill-cli info <name>")
			os.Exit(1)
		}
		name := fs.Arg(0)
		info, err := client.GetRemoteInfo(name)
		if err != nil {
			fmt.Fprintf(os.Stderr, "Error: %v\n", err)
			os.Exit(1)
		}

		latest := info.Versions[info.LatestVersion]
		fmt.Printf("📦 Skill: %s\n", info.Name)
		fmt.Printf("   Latest Version: v%s\n", info.LatestVersion)
		fmt.Printf("   Description:    %s\n", latest.Description)
		if latest.Author != "" {
			fmt.Printf("   Author:         %s\n", latest.Author)
		}
		if latest.License != "" {
			fmt.Printf("   License:        %s\n", latest.License)
		}
		if len(latest.Tags) > 0 {
			fmt.Printf("   Tags:           %s\n", strings.Join(latest.Tags, ", "))
		}
		fmt.Printf("   SHA256:         %s\n", latest.SHA256)
		fmt.Printf("   Archive Size:   %d bytes\n", latest.Size)
		fmt.Printf("   All Versions:   ")
		var verList []string
		for v := range info.Versions {
			verList = append(verList, v)
		}
		fmt.Println(strings.Join(verList, ", "))

	case "install":
		if fs.NArg() < 1 {
			fmt.Fprintln(os.Stderr, "Error: skill name required. Usage: skill-cli install <name>[@version]")
			os.Exit(1)
		}
		target := fs.Arg(0)
		var name, version string
		if strings.Contains(target, "@") {
			parts := strings.SplitN(target, "@", 2)
			name = parts[0]
			version = parts[1]
		} else {
			name = target
			version = "latest"
		}

		fmt.Printf("⬇️  Fetching '%s' (version: %s) from %s...\n", name, version, *registryURL)
		meta, err := client.Install(name, version, *skillsDir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "❌ Install failed: %v\n", err)
			os.Exit(1)
		}

		fmt.Printf("✅ Successfully installed '%s' v%s to %s/%s\n", meta.Name, meta.Version, *skillsDir, meta.Name)
		fmt.Printf("   SHA-256 Checksum Verified: %s\n", meta.SHA256)

	case "publish":
		if fs.NArg() < 1 {
			fmt.Fprintln(os.Stderr, "Error: source directory required. Usage: skill-cli publish <dir>")
			os.Exit(1)
		}
		srcDir := fs.Arg(0)
		fmt.Printf("📦 Packaging and publishing '%s' to %s...\n", srcDir, *registryURL)
		meta, err := client.Publish(srcDir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "❌ Publish failed: %v\n", err)
			os.Exit(1)
		}

		fmt.Printf("🎉 Successfully published '%s' v%s!\n", meta.Name, meta.Version)
		fmt.Printf("   Package SHA256: %s\n", meta.SHA256)
		fmt.Printf("   Package Size:   %d bytes\n", meta.Size)

	case "sync":
		fmt.Printf("🔄 Checking local skills in %s for updates against %s...\n", *skillsDir, *registryURL)
		updates, err := client.Sync(*skillsDir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "Sync error: %v\n", err)
			os.Exit(1)
		}
		if len(updates) == 0 {
			fmt.Println("✨ All local skills are up to date.")
		} else {
			fmt.Printf("🚀 Updated %d skill(s):\n", len(updates))
			for _, u := range updates {
				fmt.Printf("   ✓ %s\n", u)
			}
		}

	default:
		fmt.Fprintf(os.Stderr, "Unknown command '%s'. Run 'skill-cli help' for usage.\n", cmd)
		os.Exit(1)
	}
}
