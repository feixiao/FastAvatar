package server

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"
)
var (
	ErrCloudNotConsented = errors.New("ERR_CLOUD_NOT_CONSENTED: user has not consented to cloud processing")
	ErrInvalidIdentity   = errors.New("ERR_INVALID_IDENTITY: user_id or device_id is empty")
	ErrInvalidToken      = errors.New("ERR_INVALID_TOKEN: invalid token format or signature")
	ErrTokenExpired      = errors.New("ERR_TOKEN_EXPIRED: session token has expired")
)

type TokenClaims struct {
	SessionID string `json:"session_id"`
	UserID    string `json:"user_id"`
	DeviceID  string `json:"device_id"`
	ExpiresAt int64  `json:"expires_at"`
}
// TokenConfig holds session token signing configuration.
type TokenConfig struct {
	SecretKey string
	TokenTTL  time.Duration
}

// TokenRequest comes from Pixel or Mac client.
type TokenRequest struct {
	UserID       string `json:"user_id"`
	DeviceID     string `json:"device_id"`
	ClientType   string `json:"client_type"` // "mac" or "pixel"
	CloudConsent bool   `json:"cloud_consent"`
}

// TokenResponse returns session identification and access token.
type TokenResponse struct {
	SessionID string `json:"session_id"`
	RoomName  string `json:"room_name"` // Compatibility alias for session_id
	Token     string `json:"token"`
	ExpiresIn int64  `json:"expires_in_seconds"`
}

// TokenService creates isolated session tokens with strict PRD guardrails.
type TokenService struct {
	cfg TokenConfig
}

// NewTokenService creates a new token service.
// If SecretKey is omitted, a cryptographically random ephemeral key is generated
// instead of falling back to a hardcoded secret.
func NewTokenService(cfg TokenConfig) *TokenService {
	if cfg.TokenTTL == 0 {
		cfg.TokenTTL = 5 * time.Minute // Short-lived token per PRD
	}
	if cfg.SecretKey == "" {
		buf := make([]byte, 32)
		if _, err := rand.Read(buf); err == nil {
			cfg.SecretKey = hex.EncodeToString(buf)
		} else {
			cfg.SecretKey = fmt.Sprintf("ephemeral_%d", time.Now().UnixNano())
		}
	}
	return &TokenService{cfg: cfg}
}

// IssueToken validates consent & identity, creates an isolated session name, and signs bearer token.
func (s *TokenService) IssueToken(req TokenRequest) (*TokenResponse, error) {
	// Guardrail 1: Explicit user consent check
	if !req.CloudConsent {
		return nil, ErrCloudNotConsented
	}

	// Guardrail 2: Identity validation
	if strings.TrimSpace(req.UserID) == "" || strings.TrimSpace(req.DeviceID) == "" {
		return nil, ErrInvalidIdentity
	}

	// Guardrail 3: Isolated Session / Room Name per device/session
	roomName := fmt.Sprintf("room_sess_%s_%d", req.DeviceID, time.Now().UnixNano())

	// Sign HMAC-SHA256 Token with JSON claims and expiry (prevents delimiter injection)
	expiresAt := time.Now().Add(s.cfg.TokenTTL).Unix()
	claims := TokenClaims{
		SessionID: roomName,
		UserID:    req.UserID,
		DeviceID:  req.DeviceID,
		ExpiresAt: expiresAt,
	}
	payloadBytes, err := json.Marshal(claims)
	if err != nil {
		return nil, err
	}
	h := hmac.New(sha256.New, []byte(s.cfg.SecretKey))
	h.Write(payloadBytes)
	sig := hex.EncodeToString(h.Sum(nil))
	token := base64.RawURLEncoding.EncodeToString(payloadBytes) + "." + sig

	return &TokenResponse{
		SessionID: roomName,
		RoomName:  roomName,
		Token:     token,
		ExpiresIn: int64(s.cfg.TokenTTL.Seconds()),
	}, nil
}

// ValidateToken validates HMAC-SHA256 signature and TTL, returning extracted claims.
func (s *TokenService) ValidateToken(tokenStr string) (*TokenClaims, error) {
	if tokenStr == "" {
		return nil, ErrInvalidToken
	}

	parts := strings.Split(tokenStr, ".")
	if len(parts) != 2 {
		return nil, ErrInvalidToken
	}

	encodedPayload, sig := parts[0], parts[1]
	payloadBytes, err := base64.RawURLEncoding.DecodeString(encodedPayload)
	if err != nil {
		return nil, ErrInvalidToken
	}

	h := hmac.New(sha256.New, []byte(s.cfg.SecretKey))
	h.Write(payloadBytes)
	expectedSig := hex.EncodeToString(h.Sum(nil))

	if !hmac.Equal([]byte(sig), []byte(expectedSig)) {
		return nil, ErrInvalidToken
	}

	var claims TokenClaims
	if err := json.Unmarshal(payloadBytes, &claims); err != nil {
		return nil, ErrInvalidToken
	}
	if claims.SessionID == "" || claims.UserID == "" || claims.DeviceID == "" {
		return nil, ErrInvalidToken
	}

	if time.Now().Unix() > claims.ExpiresAt {
		return nil, ErrTokenExpired
	}

	return &claims, nil
}
