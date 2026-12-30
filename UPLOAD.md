# Upload this monorepo

The prepared local repository is outputs/github/hackios-m1971. Its local
branch is main, and the target is the public GitHub repository
QTTQQQ/hackios-m1971.

GitHub CLI is installed in Ubuntu-M1971. To authenticate from that WSL
environment, run:

    gh auth login --hostname github.com --web --git-protocol https

Complete GitHub's device authorization in a browser signed into QTTQQQ.
Do not send a password, token, or device code through chat.

Configure your Git author identity, then from the repository root run:

    git status --short
    git diff --check
    git add -A
    git diff --cached --check
    git commit -m "port: Meizu 16s M1971 HackiOS bring-up"
    gh repo create QTTQQQ/hackios-m1971 --public --source . --remote origin --push

The device-package Actions workflow runs the official HackiOS board checks
from the kernel subdirectory using the package at device/m1971.
