"""Public pytest hooks binding collected node ids to JUnit evidence.

Loaded explicitly by source_gate_v2. It neither invents outcomes nor permits
an empty collection to certify a source gate.
"""
import json
import os
from pathlib import Path
import tempfile


def pytest_addoption(parser):
    parser.addoption("--source-gate-inventory", action="store", default=None)


def pytest_collection_finish(session):
    destination = session.config.getoption("--source-gate-inventory")
    if not destination:
        raise ValueError("Source gate inventory destination is required")
    nodeids = [item.nodeid for item in session.items]
    if not nodeids or len(nodeids) != len(set(nodeids)):
        raise ValueError("Source gate collection is empty or contains duplicate node ids")
    for item in session.items:
        if any(name == "niyah_nodeid" for name, _ in item.user_properties):
            raise ValueError("Source gate reserved node id property already exists")
        item.user_properties.append(("niyah_nodeid", item.nodeid))
    path = Path(destination)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                         dir=path.parent, prefix=".inventory-", delete=False) as file:
            temporary = Path(file.name)
            json.dump({"schema": 1, "collector": "pytest_collection_finish",
                       "nodeids": sorted(nodeids)}, file, ensure_ascii=False, indent=2)
            file.write("\n")
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()
