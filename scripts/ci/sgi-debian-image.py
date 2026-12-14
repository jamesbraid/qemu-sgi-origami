#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Name, check, and publish the hash-keyed debian-sgi test image."""

import argparse
import hashlib
import os
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path


SOURCE = Path(__file__).resolve().parents[2]
DOCKERFILE = SOURCE / 'tests/docker/dockerfiles/debian-sgi.docker'
IMAGE_NAME = 'debian-sgi'


def tag(dockerfile=DOCKERFILE):
    """Return the 12-hex content tag derived from the Dockerfile's SHA-256."""
    return hashlib.sha256(Path(dockerfile).read_bytes()).hexdigest()[:12]


def registry_host(server_url):
    """Extract the registry host[:port] from a forge server URL."""
    parsed = urllib.parse.urlsplit((server_url or '').strip())
    if (parsed.scheme not in ('http', 'https') or not parsed.netloc
            or parsed.username or parsed.password):
        raise ValueError(f'invalid server URL: {server_url!r}')
    return parsed.netloc


def clean_user(user):
    """Validate and return a registry user/org segment."""
    value = (user or '').strip()
    if not value or '/' in value or any(ch.isspace() for ch in value):
        raise ValueError(f'invalid registry user: {user!r}')
    return value


def reference(server_url, user, dockerfile=DOCKERFILE):
    """Return <host>/<user>/debian-sgi:<tag> for the Dockerfile."""
    host = registry_host(server_url)
    owner = clean_user(user)
    return f'{host}/{owner}/{IMAGE_NAME}:{tag(dockerfile)}'


def exists(server_url, user, token=None, dockerfile=DOCKERFILE,
           opener=urllib.request.urlopen):
    """Return True if the Forgejo package API reports this tag published."""
    base = (server_url or '').strip().rstrip('/')
    registry_host(base)
    owner = clean_user(user)
    url = f'{base}/api/v1/packages/{owner}/container/{IMAGE_NAME}/{tag(dockerfile)}'
    headers = {'Accept': 'application/json'}
    if token:
        headers['Authorization'] = f'token {token}'
    req = urllib.request.Request(url, headers=headers)
    try:
        with opener(req, timeout=15) as resp:
            return getattr(resp, 'status', 200) == 200
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return False
        print(f'sgi-debian-image: package lookup failed (HTTP {exc.code})',
              file=sys.stderr)
        return False
    except OSError as exc:
        print(f'sgi-debian-image: package lookup failed ({exc})',
              file=sys.stderr)
        return False


def publish(server_url, user, dockerfile=DOCKERFILE, runner=subprocess.run):
    """Build and push the image unless the registry already holds its tag."""
    ref = reference(server_url, user, dockerfile)
    if runner(['docker', 'manifest', 'inspect', ref],
              capture_output=True).returncode == 0:
        print(f'sgi-debian-image: {ref} is already published')
        return 0
    context = Path(dockerfile).parent
    for argv in (['docker', 'build', '-f', str(dockerfile), '-t', ref,
                  str(context)],
                 ['docker', 'push', ref]):
        if runner(argv).returncode:
            print(f"sgi-debian-image: {' '.join(argv[:2])} failed",
                  file=sys.stderr)
            return 1
    print(f'sgi-debian-image: published {ref}')
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dockerfile', type=Path, default=DOCKERFILE)
    parser.add_argument('--server-url',
                        default=os.environ.get('GITHUB_SERVER_URL', ''))
    parser.add_argument('--user',
                        default=os.environ.get('CI_REGISTRY_USER', ''))
    parser.add_argument('command', choices=('tag', 'host', 'ref', 'exists',
                                            'publish'))
    args = parser.parse_args(argv)
    try:
        if args.command == 'tag':
            print(tag(args.dockerfile))
            return 0
        if args.command == 'host':
            print(registry_host(args.server_url))
            return 0
        if args.command == 'ref':
            print(reference(args.server_url, args.user, args.dockerfile))
            return 0
        if args.command == 'exists':
            token = os.environ.get('CI_BOT_TOKEN') or None
            return 0 if exists(args.server_url, args.user, token=token,
                               dockerfile=args.dockerfile) else 1
        return publish(args.server_url, args.user, args.dockerfile)
    except ValueError as exc:
        print(f'sgi-debian-image: {exc}', file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
