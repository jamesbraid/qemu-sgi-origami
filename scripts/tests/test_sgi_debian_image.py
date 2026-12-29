#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Tests for scripts/ci/sgi-debian-image.py and debian-sgi-image.yml."""

import contextlib
import hashlib
import importlib.util
import io
import pathlib
import re
import subprocess
import tempfile
import unittest
import urllib.error

import yaml


ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'scripts/ci/sgi-debian-image.py'
WORKFLOW = ROOT / '.github/workflows/debian-sgi-image.yml'
BUILD_WORKFLOW = ROOT / '.github/workflows/build.yml'
DOCKERFILE = ROOT / 'tests/docker/dockerfiles/debian-sgi.docker'

_SPEC = importlib.util.spec_from_file_location('sgi_debian_image', SCRIPT)
mod = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(mod)


class _Resp:
    def __init__(self, status=200):
        self.status = status

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False


class DebianImageHelperTests(unittest.TestCase):
    def test_tag_and_reference(self):
        with tempfile.TemporaryDirectory() as tmp:
            df = pathlib.Path(tmp) / 'debian-sgi.docker'
            df.write_bytes(b'FROM debian:trixie-slim\n')
            want = hashlib.sha256(b'FROM debian:trixie-slim\n').hexdigest()[:12]
            self.assertEqual(mod.tag(df), want)
            self.assertEqual(
                mod.reference('https://forge.example:8443/sub', 'owner', df),
                f'forge.example:8443/owner/debian-sgi:{want}')

    def test_invalid_url_or_user_rejected(self):
        for bad_url in ('', 'ftp://forge.example', 'forge.example',
                        'https://u@forge.example',
                        'https://u:p@forge.example'):
            with self.assertRaises(ValueError):
                mod.registry_host(bad_url)
        for bad_user in ('', 'a/b', 'has space'):
            with self.assertRaises(ValueError):
                mod.clean_user(bad_user)

    def test_exists_checks_package_api(self):
        seen = []

        def ok_open(req, timeout=15):
            seen.append((req.full_url, req.get_header('Authorization')))
            return _Resp(200)

        with tempfile.TemporaryDirectory() as tmp:
            df = pathlib.Path(tmp) / 'debian-sgi.docker'
            df.write_bytes(b'x')
            digest = mod.tag(df)
            self.assertTrue(
                mod.exists('https://forge.example/', 'owner', token='tok',
                           dockerfile=df, opener=ok_open))
            self.assertEqual(
                seen,
                [(f'https://forge.example/api/v1/packages/owner/container/'
                  f'debian-sgi/{digest}', 'token tok')])

            def missing_open(req, timeout=15):
                raise urllib.error.HTTPError(req.full_url, 404, 'Not Found',
                                             {}, None)

            self.assertFalse(
                mod.exists('https://forge.example', 'owner', dockerfile=df,
                           opener=missing_open))

            def server_error_open(req, timeout=15):
                raise urllib.error.HTTPError(req.full_url, 500, 'Error',
                                             {}, None)

            def net_error_open(req, timeout=15):
                raise OSError('connection refused')

            with contextlib.redirect_stderr(io.StringIO()):
                self.assertFalse(
                    mod.exists('https://forge.example', 'owner', dockerfile=df,
                               opener=server_error_open))
                self.assertFalse(
                    mod.exists('https://forge.example', 'owner', dockerfile=df,
                               opener=net_error_open))

    def test_publish_skips_when_already_present(self):
        calls = []

        def runner(argv, **kw):
            calls.append(argv)
            return subprocess.CompletedProcess(argv, 0)

        with contextlib.redirect_stdout(io.StringIO()):
            rc = mod.publish('https://forge.example', 'owner', runner=runner)
        self.assertEqual(rc, 0)
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0][:3], ['docker', 'manifest', 'inspect'])

    def test_publish_builds_and_pushes_when_missing(self):
        calls = []

        def runner(argv, **kw):
            calls.append(argv)
            rc = 1 if argv[:3] == ['docker', 'manifest', 'inspect'] else 0
            return subprocess.CompletedProcess(argv, rc)

        with contextlib.redirect_stdout(io.StringIO()):
            rc = mod.publish('https://forge.example', 'owner', runner=runner)
        self.assertEqual(rc, 0)
        ref = mod.reference('https://forge.example', 'owner')
        self.assertEqual([c[:2] for c in calls],
                         [['docker', 'manifest'], ['docker', 'build'],
                          ['docker', 'push']])
        self.assertEqual(
            calls[1],
            ['docker', 'build', '-f', str(DOCKERFILE), '-t', ref,
             str(DOCKERFILE.parent)])
        self.assertEqual(calls[2], ['docker', 'push', ref])


class DebianImageWorkflowTests(unittest.TestCase):
    def test_workflow_structure_and_guards(self):
        text = WORKFLOW.read_text(encoding='utf-8')
        wf = yaml.safe_load(text)
        triggers = wf.get('on', wf.get(True))
        want_paths = [
            'tests/docker/dockerfiles/debian-sgi.docker',
            'scripts/ci/sgi-debian-image.py',
            '.github/workflows/debian-sgi-image.yml',
        ]
        self.assertEqual(triggers['pull_request']['paths'], want_paths)
        self.assertEqual(triggers['push']['branches'], ['sgi-origami'])
        self.assertEqual(triggers['push']['paths'], want_paths)
        self.assertIn('workflow_dispatch', triggers)

        job = wf['jobs']['publish']
        self.assertEqual(
            job['if'],
            "${{ (github.repository == 'jamesb/qemu' || "
            "github.repository == 'irixfans/qemu') && "
            "github.server_url != 'https://github.com' && "
            "(github.event_name != 'pull_request' || "
            "github.event.pull_request.head.repo.full_name == github.repository) }}")
        self.assertIn("github.server_url != 'https://github.com'", job['if'])
        self.assertIn("github.event_name != 'pull_request'", job['if'])
        self.assertIn(
            'github.event.pull_request.head.repo.full_name == github.repository',
            job['if'])
        self.assertEqual(job['runs-on'], '${{ vars.CI_RUNNER }}')
        self.assertEqual(job['container']['image'], '${{ vars.CI_JOB_IMAGE }}')
        self.assertEqual(job['container']['credentials']['username'],
                         '${{ vars.CI_REGISTRY_USER }}')
        self.assertEqual(job['container']['credentials']['password'],
                         '${{ secrets.CI_BOT_TOKEN }}')

        checkout = job['steps'][0]
        self.assertTrue(str(checkout['uses']).startswith('actions/checkout'))
        self.assertIs(checkout['with']['persist-credentials'], False)

        pub = job['steps'][-1]
        self.assertIn('set +x', pub['run'])
        self.assertIsNone(re.search(r'(echo|cat)[^\n]*REGISTRY_TOKEN', text))
        self.assertNotRegex(text, r'(?m)^\s*(set -x|set -[a-z]*x)')

    def test_dockerfile_installs_job_container_tools(self):
        text = DOCKERFILE.read_text(encoding='utf-8')
        self.assertRegex(text, r'(?m)^\s+nodejs\s+\\$')
        self.assertRegex(text, r'(?m)^\s+curl\s+\\$')

    def test_build_workflow_splits_scripts_onto_ubuntu_runner(self):
        wf = yaml.safe_load(BUILD_WORKFLOW.read_text(encoding='utf-8'))
        jobs = wf['jobs']

        scope = jobs['build-scope']
        self.assertEqual(scope['runs-on'], 'ubuntu-24.04')
        self.assertEqual(
            set(scope['outputs']),
            {'batch', 'build', 'debug_tcg', 'debian_sgi_image', 'prebuilt',
             'visws'})
        scope_step = next(s for s in scope['steps'] if s.get('id') == 'scope')
        self.assertIn('set +x', scope_step['run'])
        self.assertIn('sgi-debian-image.py ref', scope_step['run'])
        self.assertIn('sgi-debian-image.py exists', scope_step['run'])

        scripts = jobs['linux-scripts']
        self.assertEqual(scripts['needs'], 'build-scope')
        self.assertEqual(scripts['runs-on'], 'ubuntu-24.04')
        self.assertIn("needs.build-scope.outputs.batch != 'true'",
                      scripts['if'])
        self.assertIn("needs.build-scope.outputs.build != 'true'",
                      scripts['if'])
        self.assertIn("needs.build-scope.outputs.prebuilt == 'true'",
                      scripts['if'])
        self.assertEqual(
            scripts['container']['image'],
            '${{ needs.build-scope.outputs.debian_sgi_image }}')
        self.assertEqual(scripts['container']['credentials']['username'],
                         '${{ vars.CI_REGISTRY_USER }}')
        self.assertEqual(scripts['container']['credentials']['password'],
                         '${{ secrets.CI_BOT_TOKEN }}')
        scripts_runs = '\n'.join(s.get('run', '') for s in scripts['steps'])
        self.assertIn('meson subprojects download sgi-engines origami-display',
                      scripts_runs)
        self.assertIn('scripts/ci/sgi-check scripts', scripts_runs)

        build = jobs['linux-build']
        self.assertEqual(build['needs'], 'build-scope')
        self.assertEqual(build['runs-on'], '${{ vars.CI_RUNNER }}')
        self.assertIn("needs.build-scope.outputs.build == 'true'", build['if'])
        self.assertIn("needs.build-scope.outputs.prebuilt != 'true'",
                      build['if'])

        gate = jobs['build-and-qtest']
        self.assertEqual(gate['needs'],
                         ['build-scope', 'linux-scripts', 'linux-build'])
        self.assertEqual(gate['runs-on'], 'ubuntu-24.04')
        self.assertIn('always()', gate['if'])
        gate_runs = '\n'.join(s.get('run', '') for s in gate['steps'])
        self.assertIn('sgi-check needs-passed build-scope linux-scripts',
                      gate_runs)
        self.assertIn('sgi-check needs-passed build-scope linux-build',
                      gate_runs)
        report = next(s for s in gate['steps']
                      if 'report-failure' in s.get('run', ''))
        self.assertEqual(report['env']['ONLY_IF_UNREPORTED'], 1)

        self.assertIn("needs.windows-cross.result == 'success'",
                      jobs['windows']['if'])


if __name__ == '__main__':
    unittest.main()
