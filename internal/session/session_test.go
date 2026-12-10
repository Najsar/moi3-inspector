package session

import (
	"os"
	"strings"
	"testing"
)

func TestFixture(t *testing.T) {
	f, err := os.Open("../../fixtures/session.jsonl")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	n, err := Validate(f)
	if err != nil || n != 2 {
		t.Fatalf("got %d, %v", n, err)
	}
}

func TestInvalid(t *testing.T) {
	for _, data := range []string{"{", "{}"} {
		if _, err := Validate(strings.NewReader(data)); err == nil {
			t.Fatalf("accepted %q", data)
		}
	}
}

func TestDuplicateSequence(t *testing.T) {
	data, err := os.ReadFile("../../fixtures/session.jsonl")
	if err != nil {
		t.Fatal(err)
	}
	line := strings.SplitN(string(data), "\n", 2)[0]
	if _, err := Validate(strings.NewReader(line + "\n" + line)); err == nil {
		t.Fatal("accepted duplicate sequence")
	}
}
