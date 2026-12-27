"""Stops private data, binaries or >5 MiB blobs from getting into the public repository."""
import re
import subprocess
import sys

LIMIT = 5 * 1024 * 1024
RULES = [
    ("Google sign-in", r"ya29\.[\w-]{20,}|\b1//[\w-]{20,}|\"refresh_token\"\s*:\s*\"[^\"]{10,}"),
    ("access key", r"\bgh[pousr]_[A-Za-z0-9]{30,}|github_pat_\w{30,}|\bAKIA[0-9A-Z]{16}\b|\bsk-[A-Za-z0-9_-]{24,}|xox[abprs]-[\w-]{10,}"),
    ("private key", r"-----BEGIN (?:[A-Z ]+ )?PRIVATE KEY-----"),
    ("cookie", r"\b(?:SAPISID|__Secure-[13]PSID|LOGIN_INFO)=[\w/.-]{10,}"),
    ("e-mail address", r"\b[\w.+-]+@(?:gmail|googlemail|outlook|hotmail|gmx|web|proton|protonmail|icloud|yahoo)\.\w{2,}\b"),
    ("address of a home network", r"\b192\.168\.(?!0\.1\b|1\.1\b|0\.5\b|1\.50\b)\d{1,3}\.\d{1,3}\b"),
    ("user folder", r"(?i)[a-z]:[\\/]+users[\\/]+(?!public\b|\*)[a-z0-9]+|/home/(?!user\b)[a-z][\w-]+/"),
]
FORBIDDEN = re.compile(r"(^|/)(auth\.json|queue\.json|history\.json|settings\.json|\.env[^/]*|id_[a-z0-9]+|[^/]*\.(log|pem|key|pfx|elf|pkg|sprx|prx|zip|ffpkg))$", re.I)


def git(*args):
    return subprocess.run(["git", *args], capture_output=True, check=True).stdout


problems = []
mail = git("config", "user.email").decode().strip()
if not mail.endswith("@users.noreply.github.com"):
    problems.append("the commit would show a real e-mail address: git config user.email <id>+<name>@users.noreply.github.com")
for name in git("diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z").decode().split("\0"):
    if not name:
        continue
    if FORBIDDEN.search(name):
        problems.append(f"{name}: this kind of file does not belong in the repository")
        continue
    data = git("show", f":{name}")
    if len(data) > LIMIT:
        problems.append(f"{name}: {len(data) // 1024} KB, put large files into the release instead")
    if b"\0" in data[:8000]:
        continue
    for number, line in enumerate(data.decode("utf-8", "replace").splitlines(), 1):
        if "check: ok" in line:
            continue
        for what, pattern in RULES:
            if re.search(pattern, line):
                problems.append(f"{name}:{number}: {what}")
if problems:
    sys.exit("Not committed, private data in the way:\n  " + "\n  ".join(problems))
print("check: nothing private in the staged files")
