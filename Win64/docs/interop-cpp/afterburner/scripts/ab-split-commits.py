# Splits the grouped AB0 commits into one commit per item (TNNN), without touching the working tree.
#
# For each grouped commit C (parent P) every -U0 block of `git diff P C` goes to an item of C's range:
#   - a block that only adds lines is split line by line: a line goes to the in-range item it names, and a line
#     that names none goes with the line before it (the first lines of a block, with the first item named later);
#   - any other block goes whole to the smallest in-range item it names, or to the item of the block before it
#     in the same file, or to the first item of the range.
# Item k's commit holds P plus every block of the items <= k, applied to P's file text by old-line ranges (the
# blocks of one diff never overlap, so any subset applies exactly). The last item's tree equals C's tree, which
# the script checks; a commit that is not grouped is recreated as is on the new parent.
#
# Usage: python -I ab-split-commits.py <repo> <base> <tandas.md> <commit>[:<first>-<last>] ...
# Prints the new head; moves no reference.
import os
import re
import subprocess
import sys

# AB0 T232: the temporary index goes to the afterburner TEMP, never the inherited one (C:\WINDOWS\TEMP).
AB_TEMP = r'Z:\temp\afterburner'

repo, base, tandas = sys.argv[1], sys.argv[2], sys.argv[3]
specs = sys.argv[4:]


def git(*args, data=None, env=None):
    result = subprocess.run(['git', '-C', repo] + list(args), input=data, capture_output=True, env=env)
    if result.returncode != 0:
        raise SystemExit('git ' + ' '.join(args) + ' failed: ' + result.stderr.decode('utf-8', 'replace'))
    return result.stdout


def titles():
    found = {}
    current = None
    with open(tandas, encoding='utf-8') as handle:
        for line in handle:
            match = re.match(r'^- \*\*(T\d{3})\.\*\* (.*)', line)
            if match:
                current = match.group(1)
                found[current] = match.group(2).strip()
            elif current and line.startswith('  ') and len(found[current]) < 200:
                found[current] += ' ' + line.strip()
            else:
                current = None
    return found


TITLES = titles()


def subject(item):
    text = re.sub(r'[*`]', '', TITLES.get(item, ''))
    text = re.split(r'(?<=[.:;])\s', text, maxsplit=1)[0].rstrip('.:;')
    if len(text) > 100:
        text = text[:97].rstrip() + '...'
    return 'AB0 ' + item + ': ' + text


def tags(text, items):
    return [tag for tag in re.findall(r'T\d{3}', text) if tag in items]


def parse_blocks(diff, items):
    """Returns {path: (mode, [(oldStart, oldCount, [newLines], item)])} for a -U0 diff."""
    files = {}
    path = None
    block = None
    previous_item = None

    def close():
        nonlocal block, previous_item
        if block is None:
            return
        old_start, old_count, removed, added = block
        entries = files[path][1]
        if old_count == 0 and added:
            # Pure addition: line by line.
            assigned = []
            pending = []
            for line in added:
                found = tags(line.decode('utf-8', 'replace'), items)
                if found:
                    item = found[0]
                    assigned.extend((l, item) for l in pending)
                    pending = []
                    assigned.append((line, item))
                elif assigned:
                    assigned.append((line, assigned[-1][1]))
                else:
                    pending.append(line)
            fallback = previous_item or items[0]
            assigned.extend((l, fallback) for l in pending)
            # Consecutive lines of one item become one insertion at the same old position.
            groups = []
            for line, item in assigned:
                if groups and groups[-1][1] == item:
                    groups[-1][0].append(line)
                else:
                    groups.append(([line], item))
            for lines, item in groups:
                entries.append((old_start, 0, lines, item))
            previous_item = groups[-1][1]
        else:
            text = b''.join(removed + added).decode('utf-8', 'replace')
            found = tags(text, items)
            item = min(found) if found else (previous_item or items[0])
            entries.append((old_start, old_count, added, item))
            previous_item = item
        block = None

    lines = diff.split(b'\n')
    index = 0
    mode = None
    while index < len(lines):
        line = lines[index]
        # Inside a block every '-'/'+' line is content (a header never follows a block without `diff --git`).
        if block is not None and line.startswith(b'-'):
            block[2].append(line[1:])
        elif block is not None and line.startswith(b'+'):
            block[3].append(line[1:])
        elif line.startswith(b'diff --git '):
            close()
            path = None
            mode = None
            previous_item = None
        elif line.startswith(b'new file mode ') or line.startswith(b'index '):
            parts = line.split()
            if line.startswith(b'new file mode '):
                mode = parts[3].decode()
            elif len(parts) > 2:
                mode = mode or parts[2].decode()
        elif line.startswith(b'+++ '):
            path = line[6:].decode('utf-8') if line != b'+++ /dev/null' else None
            files.setdefault(path, (mode, []))
        elif line.startswith(b'@@ '):
            close()
            match = re.match(rb'@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@', line)
            old_start = int(match.group(1))
            old_count = int(match.group(2)) if match.group(2) is not None else 1
            block = [old_start, old_count, [], []]
        elif block is not None and line.startswith(b'-'):
            block[2].append(line[1:])
        elif block is not None and line.startswith(b'+'):
            block[3].append(line[1:])
        elif line.startswith(b'\\ No newline'):
            raise SystemExit('a file without final newline is not supported: ' + str(path))
        index += 1
    close()
    # AB_SPLIT_PATH_ITEM="<path prefix>=<item>": every block of a file under that prefix goes to that item (a
    # document of an item that names no item number, such as NSLink's numbered note for T125).
    override = os.environ.get('AB_SPLIT_PATH_ITEM', '')
    if override:
        prefix, _, forced = override.partition('=')
        if forced in items:
            for name, (file_mode, entries) in files.items():
                if name.startswith(prefix):
                    entries[:] = [(e[0], e[1], e[2], forced) for e in entries]
    return files


def apply_blocks(old, entries, eol_of):
    """old: list of lines with their ends; entries: (oldStart, oldCount, newLines, item) in file order."""
    out = []
    cursor = 0
    for old_start, old_count, new_lines, _ in sorted(entries, key=lambda e: (e[0] if e[1] else e[0] + 0.5)):
        # For a pure insertion, oldStart is the line after which the lines go; otherwise it is the first line.
        start = old_start if old_count == 0 else old_start - 1
        out.extend(old[cursor:start])
        out.extend(line + eol_of(line) for line in new_lines)
        cursor = start + old_count
    out.extend(old[cursor:])
    return b''.join(out)


def split_commit(new_parent, commit, first, last):
    old_parent = git('rev-parse', commit + '^').decode().strip()
    items = ['T%03d' % n for n in range(int(first[1:]), int(last[1:]) + 1)]
    diff = git('diff', '-U0', '--no-color', '--no-renames', old_parent, commit)
    files = parse_blocks(diff, items)
    author = git('log', '-1', '--format=%an%x00%ae%x00%ad', '--date=raw', commit).decode().split('\x00')
    env = dict(os.environ)
    env.update(GIT_AUTHOR_NAME=author[0], GIT_AUTHOR_EMAIL=author[1], GIT_AUTHOR_DATE=author[2].strip(),
               GIT_INDEX_FILE=os.path.join(AB_TEMP, 'ab-split.index'))
    originals = {}
    for path in files:
        listed = git('ls-tree', old_parent, '--', path)
        originals[path] = git('show', old_parent + ':' + path) if listed else b''
    parent = new_parent
    for position, item in enumerate(items):
        git('read-tree', old_parent, env=env)
        for path, (mode, entries) in files.items():
            chosen = [e for e in entries if items.index(e[3]) <= position]
            if not chosen:
                continue
            old_text = originals[path]
            old_lines = old_text.splitlines(keepends=True)
            crlf = b'\r\n' in old_text[:4096] or any(e[2] and e[2][0].endswith(b'\r') for e in entries)

            def eol_of(line, crlf=crlf):
                return b'\n' if line.endswith(b'\r') or not crlf else b'\r\n'

            content = apply_blocks(old_lines, chosen, lambda line: b'\n')
            blob = git('hash-object', '-w', '--stdin', data=content).decode().strip()
            file_mode = mode if mode and mode.isdigit() else git('ls-tree', commit, '--', path).split()[0].decode()
            git('update-index', '--add', '--cacheinfo', file_mode + ',' + blob + ',' + path, env=env)
        tree = git('write-tree', env=env).decode().strip()
        message = subject(item) + '\n\nSplit from ' + commit[:9] + ' (one commit per item).\n'
        parent = git('commit-tree', tree, '-p', parent, '-F', '-', data=message.encode(), env=env).decode().strip()
    final_tree = git('rev-parse', parent + '^{tree}').decode().strip()
    wanted = git('rev-parse', commit + '^{tree}').decode().strip()
    if final_tree != wanted:
        raise SystemExit('tree mismatch after ' + commit + ': ' + final_tree + ' != ' + wanted)
    return parent


def recreate(new_parent, commit):
    tree = git('rev-parse', commit + '^{tree}').decode().strip()
    author = git('log', '-1', '--format=%an%x00%ae%x00%ad', '--date=raw', commit).decode().split('\x00')
    env = dict(os.environ)
    env.update(GIT_AUTHOR_NAME=author[0], GIT_AUTHOR_EMAIL=author[1], GIT_AUTHOR_DATE=author[2].strip())
    message = git('log', '-1', '--format=%B', commit)
    return git('commit-tree', tree, '-p', new_parent, '-F', '-', data=message, env=env).decode().strip()


head = git('rev-parse', base).decode().strip()
for spec in specs:
    commit, _, span = spec.partition(':')
    if span:
        first, last = span.split('-')
        head = split_commit(head, commit, first, last)
    else:
        head = recreate(head, commit)
    print(spec, '->', head[:10], flush=True)
print(head)
