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
		if !strings.Contains(env, `("`+key+`"`) {
			t.Errorf("-%s documents %s, but loadEnvironment never reads it", f.Name, m[1])
		}
	})
}

func TestVMCSettingsFromEnvironment(t *testing.T) {
	t.Setenv("VMC_TEMPLATE", "shared.bin")
	t.Setenv("VMC_HISTORY", "10")
	oldT, oldH := *vmcTemplate, *vmcHistory
	t.Cleanup(func() { *vmcTemplate, *vmcHistory = oldT, oldH })
	if err := loadEnvironment(); err != nil {
		t.Fatal(err)
	}
	if *vmcTemplate != "shared.bin" || *vmcHistory != 10 {
		t.Fatalf("vmc-template=%q vmc-history=%d", *vmcTemplate, *vmcHistory)
	}
}

// A setting the server can't read must stop it: RO=yes served read-write.
func TestBadEnvironmentRefused(t *testing.T) {
	for name, value := range map[string]string{"RO": "yes", "MAX_DEVICES": "two", "VMC_HISTORY": "ten", "PROTO": "v2"} {
		t.Run(name, func(t *testing.T) {
			t.Setenv(name, value)
			if err := loadEnvironment(); err == nil || !strings.Contains(err.Error(), name) {
				t.Fatalf("%s=%s: %v", name, value, err)
			}
		})
	}
}
