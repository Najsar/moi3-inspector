package main

import (
	"flag"
	"fmt"
	"os"

	"github.com/Najsar/moi3-inspector/internal/session"
)

func main() {
	path := flag.String("input", "", "Path to a synthetic or sanitized JSONL session")
	flag.Parse()
	if *path == "" {
		fmt.Fprintln(os.Stderr, "Use -input <session.jsonl>; live collection is not implemented.")
		os.Exit(2)
	}
	f, err := os.Open(*path)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer f.Close()
	n, err := session.Validate(f)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	fmt.Printf("Validated %d records\n", n)
}
