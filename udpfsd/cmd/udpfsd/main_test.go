package main

import (
	"flag"
	"os"
	"regexp"
	"strings"
	"testing"
)

// Every flag whose help names an environment variable must be read from it
// in loadEnvironment: the Docker image is configured only through the
// environment, so a missing lookup turns the feature off without a word.
func TestEveryDocumentedEnvVarIsRead(t *testing.T) {
	src, err := os.ReadFile("main.go")
	if err != nil {
		t.Fatal(err)
	}
	body := string(src)
	start := strings.Index(body, "func loadEnvironment()")
	end := strings.Index(body, "func envVarLookup(")
	if start < 0 || end < start {
		t.Fatal("loadEnvironment not found")
	}
	env := body[start:end]
	envName := regexp.MustCompile(`Environment variable: ([A-Z0-9_]+)`)
	flag.VisitAll(func(f *flag.Flag) {
		m := envName.FindStringSubmatch(f.Usage)
		if m == nil {
			return
		}
		key := strings.ToLower(strings.ReplaceAll(m[1], "_", "-"))
		if !strings.Contains(env, `envVarLookup("`+key+`"`) {
			t.Errorf("-%s documents %s, but loadEnvironment never reads it", f.Name, m[1])
		}
	})
}

func TestVMCSettingsFromEnvironment(t *testing.T) {
	t.Setenv("VMC_TEMPLATE", "shared.bin")
	t.Setenv("VMC_HISTORY", "10")
	oldT, oldH := *vmcTemplate, *vmcHistory
	t.Cleanup(func() { *vmcTemplate, *vmcHistory = oldT, oldH })
	loadEnvironment()
	if *vmcTemplate != "shared.bin" || *vmcHistory != 10 {
		t.Fatalf("vmc-template=%q vmc-history=%d", *vmcTemplate, *vmcHistory)
	}
}

func TestAdminAPISettingsFromEnvironment(t *testing.T) {
	t.Setenv("ADMIN_API", "127.0.0.1:8080")
	t.Setenv("ADMIN_TOKEN_FILE", "token.txt")
	oldAddr, oldFile := *adminAPIAddr, *adminTokenFile
	t.Cleanup(func() { *adminAPIAddr, *adminTokenFile = oldAddr, oldFile })
	loadEnvironment()
	if *adminAPIAddr != "127.0.0.1:8080" || *adminTokenFile != "token.txt" {
		t.Fatalf("admin-api=%q admin-token-file=%q", *adminAPIAddr, *adminTokenFile)
	}
}
