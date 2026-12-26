import os

GAME_BATCH_ENV = "MU_GAME_TESTS"


def require_game_batch(selected=None):
    if os.environ.get(GAME_BATCH_ENV) != "1":
        raise SystemExit("Set MU_GAME_TESTS=1 to enable game tests.")


if __name__ == "__main__":
    require_game_batch()
