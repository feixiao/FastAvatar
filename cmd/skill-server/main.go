package main

import (
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"os/signal"
	"syscall"

	"avatar/pkg/skillhub"
)

func main() {
	port := flag.Int("port", 8088, "HTTP port for Skill Registry server")
	dataDir := flag.String("data", "./data/skillhub", "Directory for registry storage & packages")
	flag.Parse()

	server, err := skillhub.NewServer(*dataDir)
	if err != nil {
		log.Fatalf("Failed to initialize skill registry: %v", err)
	}

	mux := http.NewServeMux()
	server.RegisterRoutes(mux)

	addr := fmt.Sprintf(":%d", *port)
	httpServer := &http.Server{
		Addr:    addr,
		Handler: mux,
	}

	go func() {
		log.Printf("🚀 Skill Registry server running on http://localhost:%d", *port)
		log.Printf("📦 Storage directory: %s", *dataDir)
		if err := httpServer.ListenAndServe(); err != nil && err != http.ErrServerClosed {
			log.Fatalf("Server error: %v", err)
		}
	}()

	sigChan := make(chan os.Signal, 1)
	signal.Notify(sigChan, os.Interrupt, syscall.SIGTERM)
	<-sigChan

	log.Println("Shutting down Skill Registry server...")
}
