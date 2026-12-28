#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
exec bash libs/PluginKit/scripts/install-au.sh "build/VarispeedDelay_artefacts/Release/AU/VarispeedDelay.component" "$@"
