package session

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"time"
)

type Record struct {
	SchemaVersion int             `json:"schema_version"`
	SessionID     string          `json:"session_id"`
	BootID        string          `json:"boot_id"`
	Seq           uint64          `json:"seq"`
	Timestamp     time.Time       `json:"ts_utc"`
	MonotonicMS   *uint64         `json:"monotonic_ms"`
	Source        string          `json:"source"`
	Type          string          `json:"type"`
	Payload       json.RawMessage `json:"payload"`
}

// Validate checks a single session stream without retaining its records in memory.
func Validate(r io.Reader) (int, error) {
	s := bufio.NewScanner(r)
	s.Buffer(make([]byte, 4096), 256*1024)
	n := 0
	var last Record
	for s.Scan() {
		var v Record
		if err := json.Unmarshal(s.Bytes(), &v); err != nil {
			return n, fmt.Errorf("line %d: %w", n+1, err)
		}
		if v.SchemaVersion != 1 || v.SessionID == "" || v.BootID == "" || v.Seq == 0 || v.Timestamp.IsZero() || v.MonotonicMS == nil || v.Source == "" || v.Type == "" || len(v.Payload) == 0 {
			return n, fmt.Errorf("line %d: missing or invalid required field", n+1)
		}
		if n > 0 && (v.SessionID != last.SessionID || v.BootID != last.BootID || v.Seq <= last.Seq || *v.MonotonicMS < *last.MonotonicMS) {
			return n, fmt.Errorf("line %d: inconsistent session or event ordering", n+1)
		}
		last = v
		n++
	}
	if err := s.Err(); err != nil {
		return n, err
	}
	return n, nil
}
