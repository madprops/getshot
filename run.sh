#!/usr/bin/env bash
# Builds getshot with Nix and runs it, so it can be tried without installing.
#
#   ./run.sh              region capture
#   ./run.sh window       the active window
#   ./run.sh monitor      the active monitor
#   ./run.sh --help       everything else
#
# Arguments are passed straight to getshot.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Flakes only see files that git knows about; a new source file has to be
# "git add"ed before this picks it up.
nix build "$here" --out-link "$here/result"

if [ "$#" -eq 0 ]; then
  set -- region
fi

exec "$here/result/bin/getshot" "$@"
