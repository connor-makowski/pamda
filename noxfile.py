import nox

nox.options.default_venv_backend = "uv"


@nox.session(python=["3.11", "3.12", "3.13", "3.14", "3.15"])
def tests(session):
    # 1. Test compiled C++ extension build
    session.run_install(
        "uv",
        "sync",
        "--extra",
        "dev",
        "--reinstall-package",
        "pamda",
        external=True,
        env={"PAMDA_REQUIRE_CPP": "1"},
    )
    session.run("pytest", env={"PAMDA_REQUIRE_CPP": "1"})

    # 2. Test pure Python fallback build
    session.run_install(
        "uv",
        "sync",
        "--extra",
        "dev",
        "--reinstall-package",
        "pamda",
        external=True,
        env={"PAMDA_NO_BUILD": "1"},
    )
    session.run("pytest", env={"PAMDA_REQUIRE_PYTHON": "1"})
