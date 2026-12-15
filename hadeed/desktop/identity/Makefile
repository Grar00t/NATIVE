# Called from NATIVE's `make verify-nexus` as: $(MAKE) -C c11-identity verify
PY ?= python3 -I
verify:
	$(PY) tools/validate_tokens.py tokens/c11.tokens.json tokens/c11.tokens.schema.json
	$(PY) tools/contrast.py tokens/c11.tokens.json
	$(PY) -m unittest discover -s tests
.PHONY: verify
