"""Commit and tag each firmware build before compilation."""
import datetime
from pathlib import Path
import re
import subprocess
from zoneinfo import ZoneInfo


VERSION_FILE = "firmware/version.txt"
BUILD_PATHS = ("firmware", "web", "tools", "Cargo.toml", "Cargo.lock", "build.rs")


def git(project, *arguments):
    return subprocess.check_output(
        ["git", "-C", str(project), *arguments], text=True).strip()


def read_version(project):
    version = (Path(project) / VERSION_FILE).read_text().strip()
    if re.fullmatch(r"[0-9]{14}", version) is None:
        raise ValueError("firmware version must be yyyymmddhhmmss")
    datetime.datetime.strptime(version, "%Y%m%d%H%M%S")
    return version


def require_committed_sources(project):
    changes = git(project, "status", "--porcelain", "--untracked-files=all",
                  "--", *BUILD_PATHS)
    if changes:
        raise ValueError("commit firmware, web and tools changes before building:\n" + changes)


def verify_build(project):
    require_committed_sources(project)
    version = read_version(project)
    revision = git(project, "rev-parse", "HEAD")
    if git(project, "rev-parse", "refs/tags/" + version + "^{commit}") != revision:
        raise ValueError("firmware version tag must point to the build commit")
    return version, revision


def verify_fresh_build(project, source):
    """Require the new tag to identify only this invocation's version change."""
    version, revision = verify_build(project)
    if (git(project, "rev-list", "--parents", "-n", "1", revision).split() != [revision, source]
            or git(project, "diff", "--name-only", source, revision) != VERSION_FILE):
        raise ValueError("expected a fresh firmware stamp on the checked source commit")
    return version, revision


def prepare_build(project):
    """Only the stamp is committed here; callers must commit their work first."""
    project = Path(project).resolve()
    require_committed_sources(project)
    if git(project, "diff", "--cached", "--name-only"):
        raise ValueError("clear the Git index before creating the build commit")
    version = datetime.datetime.now(ZoneInfo("Europe/Berlin")).strftime("%Y%m%d%H%M%S")
    if git(project, "tag", "--list", version):
        raise ValueError("firmware version tag already exists: " + version)
    (project / VERSION_FILE).write_text(version + "\n")
    git(project, "add", "--", VERSION_FILE)
    git(project, "commit", "-m", "build: stamp firmware " + version)
    git(project, "tag", version)
    return verify_build(project)
