# SPDX-License-Identifier: BSD-3-Clause
"""A citation role for the SGI machine pages.

``:src:`007-3439-002 p. 2-15``` cites a source from
hw/mips/sgi/models/references.yaml by its id and adds a locator. It
renders as ``[007-3439-002, p. 2-15]``, linked to that source's entry on
the generated References page. An id the page does not list is an
undefined label, so a build with warnings as errors rejects it.

``:re:`crime devices/gbe/gbe.md#anchor @e2a8655271bf; software expectation;
software``` cites a page of a reverse-engineering repository at a commit,
with the hardware rating and kind of source it rests on. A malformed one
is an error.
"""

import os
import re
import sys

from docutils import nodes
from sphinx import addnodes

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..",
                                "scripts"))
from sgi_model import re_citation  # noqa: E402

__version__ = "1.0"


def label(source_id):
    return "sgi-ref-" + re.sub(r"[^a-z0-9]+", "-", source_id.lower()).strip("-")


def src_role(name, rawtext, text, lineno, inliner, options=None, content=None):
    # A line wrap can fall between the id and its locator.
    parts = text.split(None, 1)
    source_id = parts[0]
    locator = " ".join(parts[1].split()) if len(parts) > 1 else ""
    shown = f"[{source_id}, {locator}]" if locator else f"[{source_id}]"
    ref = addnodes.pending_xref(rawtext, refdomain="std", reftype="ref",
                                reftarget=label(source_id), refexplicit=True,
                                refwarn=True)
    ref += nodes.inline(shown, shown, classes=["sgi-cite"])
    return [ref], []


def re_role(name, rawtext, text, lineno, inliner, options=None, content=None):
    try:
        cite = re_citation.parse(text)
    except ValueError as exc:
        msg = inliner.reporter.error(f":re: citation: {exc}", line=lineno)
        return [inliner.problematic(rawtext, rawtext, msg)], [msg]
    node = nodes.reference(rawtext, cite.shown(), refuri=cite.url(),
                           classes=["sgi-cite"])
    return [node], []


def setup(app):
    app.add_role("src", src_role)
    app.add_role("re", re_role)
    return {"version": __version__, "parallel_read_safe": True,
            "parallel_write_safe": True}
