# SPDX-License-Identifier: GPL-3.0-or-later
"""SimpleFIN access for the feed trial (docs/PLAN.md, check 2).

The access URL can read every connected account, so it lives only in the
system credential store (Windows Credential Manager, reached from WSL) and
in memory. Nothing here prints it, logs it, or puts it on a command line.
"""
import base64
import json
import os
import subprocess
import urllib.error
import urllib.parse
import urllib.request

TARGET = "Hasten/SimpleFIN"  # The credential's name; the app will read the same one.
HOST = "simplefin.org"
# SimpleFIN's firewall refuses Python's default user agent (Cloudflare error
# 1010) before the request reaches SimpleFIN, so every request names a
# generic client.
USER_AGENT = "hasten-feed/0.1"
POWERSHELL = "/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe"
_SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "credential.ps1")


class FeedError(Exception):
    """A failure whose message is safe to show: it never holds the secret."""


def _refusal(error, what):
    """Explains an HTTP refusal, telling SimpleFIN's apart from its firewall's."""
    body = error.read(300)
    if b"error code: 10" in body:
        return FeedError("SimpleFIN's firewall turned the request away before it reached SimpleFIN "
                         f"(Cloudflare {body.decode(errors='replace').strip()}). Nothing was used up.")
    return FeedError(what)


def _credential(action, secret=None):
    script = subprocess.run(["wslpath", "-w", _SCRIPT], capture_output=True, text=True, check=True).stdout.strip()
    command = [POWERSHELL, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
               "-File", script, action, TARGET]
    return subprocess.run(command, input=secret or "", capture_output=True, text=True)


def stored():
    return _credential("exists").returncode == 0


def store(access_url):
    result = _credential("write", access_url)
    if result.returncode != 0:
        raise FeedError("Windows Credential Manager refused the access URL.")


def access_url():
    result = _credential("read")
    if result.returncode == 2:
        raise FeedError("No SimpleFIN connection is stored. Run tools/feed/claim first.")
    if result.returncode != 0 or not result.stdout:
        raise FeedError("Windows Credential Manager couldn't be read.")
    return result.stdout.strip()


def _simplefin(url):
    """Checks that a URL is HTTPS on SimpleFIN's own servers."""
    parts = urllib.parse.urlsplit(url)
    host = (parts.hostname or "").lower()
    if parts.scheme != "https" or not (host == HOST or host.endswith("." + HOST)):
        raise FeedError("That doesn't point at SimpleFIN's servers, so it wasn't used.")
    return parts


def claim(setup_token):
    """Exchanges a setup token, once, for the access URL."""
    try:
        padded = setup_token.strip() + "=" * (-len(setup_token.strip()) % 4)
        claim_url = base64.b64decode(padded, validate=True).decode("ascii")
    except (ValueError, UnicodeDecodeError):
        raise FeedError("That isn't a SimpleFIN setup token.") from None
    _simplefin(claim_url)
    request = urllib.request.Request(claim_url, data=b"", method="POST", headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            url = response.read(4096).decode("ascii", errors="replace").strip()
    except urllib.error.HTTPError as error:
        if error.code == 403:
            raise _refusal(error, "SimpleFIN refused the token: it has been used already, or was revoked. "
                                  "Create a new one.") from None
        raise FeedError(f"SimpleFIN answered with HTTP {error.code}.") from None
    except urllib.error.URLError:
        raise FeedError("SimpleFIN couldn't be reached.") from None
    if not url.startswith("https://"):
        raise FeedError("SimpleFIN's answer wasn't an access URL. Nothing was stored.")
    parts = _simplefin(url)
    if not parts.username or not parts.password:
        raise FeedError("SimpleFIN's answer wasn't an access URL. Nothing was stored.")
    return url


def accounts(url, start=None, end=None, balances_only=False):
    """GET /accounts: returns the raw response bytes."""
    parts = _simplefin(url)
    query = {}
    if start is not None:
        query["start-date"] = str(int(start))
    if end is not None:
        query["end-date"] = str(int(end))
    if balances_only:
        query["balances-only"] = "1"
    netloc = parts.hostname + (f":{parts.port}" if parts.port else "")
    path = parts.path.rstrip("/") + "/accounts"
    target = urllib.parse.urlunsplit(("https", netloc, path, urllib.parse.urlencode(query), ""))
    login = f"{urllib.parse.unquote(parts.username)}:{urllib.parse.unquote(parts.password)}"
    request = urllib.request.Request(target, headers={
        "User-Agent": USER_AGENT,
        "Authorization": "Basic " + base64.b64encode(login.encode()).decode("ascii")})
    try:
        with urllib.request.urlopen(request, timeout=120) as response:
            return response.read()
    except urllib.error.HTTPError as error:
        if error.code == 403:
            raise _refusal(error, "SimpleFIN refused the stored access: the connection was removed or revoked.") from None
        if error.code == 402:
            raise FeedError("SimpleFIN wants payment: the subscription has lapsed.") from None
        raise FeedError(f"SimpleFIN answered with HTTP {error.code}.") from None
    except urllib.error.URLError:
        raise FeedError("SimpleFIN couldn't be reached.") from None


def summary(raw):
    """Counts only: accounts, institutions and SimpleFIN's messages."""
    data = json.loads(raw)
    found = data.get("accounts", [])
    institutions = {(a.get("org") or {}).get("domain") or (a.get("org") or {}).get("name") for a in found}
    return len(found), len(institutions - {None}), len(data.get("errors", []))
