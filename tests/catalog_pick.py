#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pick catalogue models by property, so that no test names one.

Reads `fyai catalog export --output json` on standard input. Writes one line
for each offering of PROVIDER that matches: the model name and the id that the
provider gives it.
"""
import argparse
import json
import sys

parser = argparse.ArgumentParser()
parser.add_argument("provider")
parser.add_argument("--renamed", action="store_true",
                    help="the provider id differs from the name")
parser.add_argument("--cap", help="the model has this capability")
parser.add_argument("--no-cap", help="the model does not have this capability")
args = parser.parse_args()

catalog = json.load(sys.stdin)
caps = {m["name"]: m.get("capabilities", []) for m in catalog["models"]}
found = []
for provider in catalog["providers"]:
    if provider["name"] != args.provider:
        continue
    for offering in provider.get("models", []):
        name = offering["canonical_id"]
        wire = offering.get("provider_model_id", name)
        if (name not in caps or
                (args.renamed and name == wire) or
                (args.cap and args.cap not in caps[name]) or
                (args.no_cap and args.no_cap in caps[name])):
            continue
        found.append((name, wire))
if not found:
    sys.exit("catalog_pick: no model of %s matches" % args.provider)
for name, wire in sorted(found):
    print(name, wire)
