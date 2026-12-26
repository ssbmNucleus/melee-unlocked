"""Let a CTest WILL_FAIL case pass only for its assertion failure (exit 1)."""

import subprocess
import sys


if __name__ == "__main__":
    try:
        result = subprocess.run(sys.argv[1:]).returncode
    except OSError as error:
        print(f"Could not start fixture: {error}")
        sys.exit(0)  # CTest reports failure.
    if result not in (0, 1):
        print(f"Fixture failed to run to an assertion (exit {result})")
    sys.exit(int(result == 1))
