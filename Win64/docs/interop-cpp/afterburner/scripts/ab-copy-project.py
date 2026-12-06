# T182 (final phase): copies a tutorial project folder and every `../<sibling>` folder its .nsproj names into
# <destination>, leaving out obj and bin, so a measurement starts cold and the original tree is only read.
# Usage: python ab-copy-project.py <project.nsproj> <destination>
import os
import re
import shutil
import sys

project, destination = sys.argv[1], sys.argv[2]
source_dir = os.path.dirname(os.path.abspath(project))
parent_dir = os.path.dirname(source_dir)
with open(project, encoding='utf-8-sig') as handle:
    text = handle.read()
folders = [os.path.basename(source_dir)] + sorted(set(re.findall(r'"\.\./([^/"]+)/', text)))
for folder in folders:
    shutil.copytree(os.path.join(parent_dir, folder), os.path.join(destination, folder),
                    ignore=shutil.ignore_patterns('obj', 'bin'))
print(os.path.join(destination, os.path.basename(source_dir)))
