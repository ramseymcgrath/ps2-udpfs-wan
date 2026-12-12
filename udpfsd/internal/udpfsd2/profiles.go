package udpfsd2

import (
	"path"
	"strings"
)

// profilePath sends a path under VMC/ to VMC/<profile>/ for a console with
// a profile. It cleans the path first, so .. can't leave the profile's
// folder. Without a profile, or for a path outside VMC, it returns the path
// unchanged.
func profilePath(profile, name string) string {
	if profile == "" {
		return name
	}
	clean := path.Clean(strings.TrimLeft(strings.ReplaceAll(name, "\\", "/"), "/"))
	first, rest, hasRest := strings.Cut(clean, "/")
	if !strings.EqualFold(first, "VMC") {
		return name
	}
	if !hasRest {
		return "VMC/" + profile
	}
	return "VMC/" + profile + "/" + rest
}
