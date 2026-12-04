"""Run each boot in a clean process with the previous boot's actual NVS result record."""
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory(prefix="c3-ota-tests-") as directory:
    for boot_sequence in [
        ("contention",), ("digest",), ("signature",), ("product",),
        ("interrupted", "recover_interrupted"),
        ("commit", "activation_interrupted"),
        ("commit", "confirm", "confirmed"),
        ("commit", "reject", "rollback"),
    ]:
        record = Path(directory) / ("-".join(boot_sequence) + ".nvs")
        for phase in boot_sequence:
            subprocess.run([sys.argv[1], phase, record], check=True)
