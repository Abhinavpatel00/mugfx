#!/usr/bin/env python3
"""Write a temporary backend that requests Vulkan 1.1; never edits the source."""
import sys
from pathlib import Path
if len(sys.argv) != 2:
    raise SystemExit('usage: force_vulkan11.py OUTPUT')
src = Path('vk_mobile.c').read_text()
old = 'uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;'
if src.count(old) != 1:
    raise SystemExit('backend version selection changed: audit forced-1.1 tests')
Path(sys.argv[1]).write_text(src.replace(old, 'uint32_t instance_version = VK_API_VERSION_1_1;'))
