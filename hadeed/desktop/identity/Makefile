# Run: make -C hadeed/desktop/identity verify  (Python checks; not part of verify-nexus)
PY ?= python3 -I
verify:
	$(PY) tools/validate_tokens.py tokens/c11.tokens.json tokens/c11.tokens.schema.json
	$(PY) tools/contrast.py tokens/c11.tokens.json
	$(PY) -m unittest discover -s tests
.PHONY: verify
