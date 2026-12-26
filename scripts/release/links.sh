# Sourced by build-udpfsd.sh and package.sh. Needs ROOT.
# Links into the source tree don't resolve inside a zip: point them at GitHub.
REPO_URL="${REPO_URL:-https://github.com/ramseymcgrath/ps2-udpfs-wan}"
REF="$(git -C "$ROOT" rev-parse HEAD)"

# Prints a Markdown file that ships alone. $2 is its folder in the repo.
github_links() {
  sed -E "s#\]\(([^):\#][^):]*)\)#](${REPO_URL}/blob/${REF}/$2/\1)#g" "$1"
}

# Prints README.md or a file of docs/, which ship together.
source_links() {
  sed -E "s#\]\((\.\./)?((udpfsd|neutrino|nhddl|examples|scripts)[/)])#](${REPO_URL}/tree/${REF}/\2#g" "$1"
}
