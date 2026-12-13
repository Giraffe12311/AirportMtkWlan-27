#!/usr/bin/env python3
"""Decode ioreg's XML, including driver logs published on the parent PCI node."""
import plistlib, sys

def walk(obj):
    if isinstance(obj, dict):
        if 'SimpleMtkWlanLog' in obj:
            print('=== SimpleMtkWlanLog ===')
            print(obj['SimpleMtkWlanLog'])
        props={k:v for k,v in obj.items() if k.startswith('SP5')}
        if props:
            print('=== SP5 properties ===')
            for k,v in props.items():print(k,repr(v))
        for v in obj.values():walk(v)
    elif isinstance(obj, list):
        for v in obj:walk(v)

with open(sys.argv[1],'rb') as f:walk(plistlib.load(f))
