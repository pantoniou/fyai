# SPDX-License-Identifier: MIT
# A self-hosted OpenAI-compatible server, the mock, as the provider `local`
# of the branch catalogue, with a few open models.
"$FYAI_BIN" catalog export "$TEST_DIR/catalog.yaml" >/dev/null 2>&1 ||
	fail "fyai catalog export"
"$PYTHON" -I - "$TEST_DIR/catalog.yaml" "$MOCK_URL" <<'PY' || fail "catalog edit"
import sys
import yaml

path, url = sys.argv[1:]
cat = yaml.safe_load(open(path))
cat["providers"].append({
    "name": "local",
    "root_url": url,
    "endpoints": [{
        "protocol": "chat_completions",
        "endpoint": "/v1/chat/completions",
        "local_tools": ["function_calling"],
        "capabilities": {
            "streaming_supported": True,
            "function_calling_supported": True,
            "parallel_tool_calls_supported": True,
            "system_prompt_supported": True,
        },
    }],
    "models": [{"canonical_id": m, "provider_model_id": m}
               for m in ("deepseek-v4-pro", "glm-5.3", "gpt-oss-120b",
                         "kimi-k3", "qwen3.8-max")],
})
yaml.safe_dump(cat, open(path, "w"), sort_keys=False)
PY
"$FYAI_BIN" catalog import "$TEST_DIR/catalog.yaml" >/dev/null 2>&1 ||
	fail "fyai catalog import: $("$FYAI_BIN" catalog import "$TEST_DIR/catalog.yaml" 2>&1)"
"$FYAI_BIN" model local/glm-5.3 >/dev/null 2>&1 || fail "fyai model local/glm-5.3: $("$FYAI_BIN" model local/glm-5.3 2>&1)"
