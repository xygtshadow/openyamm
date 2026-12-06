#!/usr/bin/env bash
# Calls one tool of the running game's MCP server (tools/MCP.md) and prints its answer.
#
#   tools/mcp_call.sh get_overview
#   tools/mcp_call.sh get_party '{"member":2}'
#   tools/mcp_call.sh run_console_command '{"command":"saves"}'
#   tools/mcp_call.sh --image shot.jpg take_screenshot '{"max_size":1920}'
#
# The port is OPENYAMM_MCP_PORT, else 39393. Exits 1 when the game does not answer or the tool reports an error.
set -euo pipefail

image=""
if [[ "${1:-}" == "--image" ]]; then
    image="${2:?--image needs a file name}"
    shift 2
fi

tool="${1:?usage: mcp_call.sh [--image <file>] <tool> [<json arguments>]}"
arguments="${2:-{\}}"
port="${OPENYAMM_MCP_PORT:-39393}"

response="$(curl -sS --max-time 30 -X POST "http://127.0.0.1:${port}/mcp" \
    -H 'Content-Type: application/json' \
    --data-binary "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"${tool}\",\"arguments\":${arguments}}}")" \
    || { echo "The game's MCP server does not answer on port ${port}: is the game running with OPENYAMM_MCP_PORT?" >&2; exit 1; }

MCP_IMAGE="$image" python3 -I -c '
import base64, json, os, sys

response = json.loads(sys.stdin.read())
if "error" in response:
    print(response["error"].get("message", response["error"]), file=sys.stderr)
    sys.exit(1)

result = response.get("result", {})
for part in result.get("content", []):
    if part.get("type") == "text":
        print(part["text"])
    elif part.get("type") == "image":
        path = os.environ.get("MCP_IMAGE")
        if path:
            with open(path, "wb") as file:
                file.write(base64.b64decode(part["data"]))
            print("saved " + path)
        else:
            print("<image " + part.get("mimeType", "") + ": pass --image <file> to save it>")

sys.exit(1 if result.get("isError") else 0)
' <<<"$response"
