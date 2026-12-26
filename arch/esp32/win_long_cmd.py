# Windows CreateProcess 32,767-char command-line workaround for ESP32 GCC.
#
# PlatformIO passes long compiler command lines via @tmpfile, but older MinGW
# GCC builds (e.g. riscv32-esp-elf-g++ 8.4.0 for ESP32-C3) expand @tmpfile back
# onto the CreateProcess command line when spawning cc1/cc1plus, hitting the
# Windows 32 KB limit and failing with:
#   "CreateProcess: No such file or directory"
#
# Moving a contiguous trailing suffix of -I include directories into CPATH
# (and C_INCLUDE_PATH/CPLUS_INCLUDE_PATH if needed) preserves exact GCC header
# search order while keeping the spawned command line well below 32 KB.

import os
import sys

Import("env")

if sys.platform == "win32":
    CMD_TRIGGER_LEN = 24000
    CMD_TARGET_LEN = 16000
    ENV_VAR_LIMIT = 28000

    def _is_gcc_driver(cmd):
        name = os.path.basename(str(cmd).strip('"')).lower()
        if name.endswith(".exe"):
            name = name[:-4]
        return name.endswith("gcc") or name.endswith("g++")

    def _tokenize_raw(text):
        """Split on unquoted whitespace while preserving every raw token verbatim."""
        tokens = []
        n = len(text)
        i = 0
        while i < n:
            while i < n and text[i].isspace():
                i += 1
            if i >= n:
                break
            start = i
            in_quotes = False
            while i < n:
                ch = text[i]
                if in_quotes:
                    if ch == "\\" and i + 1 < n and text[i + 1] == '"':
                        i += 2
                        continue
                    if ch == '"':
                        in_quotes = False
                    i += 1
                else:
                    if ch.isspace():
                        break
                    if ch == '"':
                        in_quotes = True
                    i += 1
            tokens.append(text[start:i])
        return tokens

    def _strip_wrapping_quotes(s):
        if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
            return s[1:-1]
        return s

    def _extract_include_dir(tokens, idx):
        """If tokens[idx] starts a -I include option, return (dir_path, token_count)."""
        tok = tokens[idx]
        unquoted = _strip_wrapping_quotes(tok)
        if unquoted == "-I" and idx + 1 < len(tokens):
            return _strip_wrapping_quotes(tokens[idx + 1]), 2
        if unquoted.startswith("-I") and len(unquoted) > 2:
            # Handle both "-Ipath with spaces" and -I"path with spaces"
            rest = unquoted[2:]
            return _strip_wrapping_quotes(rest), 1
        return None, 0

    def _pop_env_ci(env_dict, key_upper):
        """Remove and return an environment variable case-insensitively."""
        value = ""
        for k in list(env_dict.keys()):
            if k.upper() == key_upper:
                value = env_dict.pop(k)
        return value

    def _join_env_paths(dirs, existing):
        if not dirs:
            return existing
        joined = ";".join(dirs)
        if existing:
            return joined + ";" + existing
        return joined

    def _rewrite_gcc_call(cmd, args, env_dict):
        if not _is_gcc_driver(cmd):
            return env_dict

        tmp_path = None
        for arg in args[1:]:
            s = str(arg).strip()
            if s.startswith("@"):
                candidate = _strip_wrapping_quotes(s[1:])
                if os.path.isfile(candidate):
                    tmp_path = candidate
                    break
            elif s.startswith('"@') and s.endswith('"'):
                candidate = s[2:-1]
                if os.path.isfile(candidate):
                    tmp_path = candidate
                    break

        if not tmp_path:
            return env_dict

        try:
            with open(tmp_path, "r", encoding="utf-8") as fp:
                content = fp.read()
        except OSError:
            return env_dict

        if len(content) <= CMD_TRIGGER_LEN:
            return env_dict

        tokens = _tokenize_raw(content)
        if not tokens:
            return env_dict

        # Map contiguous token ranges belonging to -I flags.
        # Keep scanning in order so we can walk backwards strictly over a suffix.
        items = []  # (start_idx, end_idx, include_dir_or_None)
        i = 0
        while i < len(tokens):
            inc_dir, span = _extract_include_dir(tokens, i)
            if span > 0:
                items.append((i, i + span, inc_dir))
                i += span
            else:
                items.append((i, i + 1, None))
                i += 1

        # Compute current serialized length (tokens joined by single space + newline).
        cur_len = sum(len(t) for t in tokens) + len(tokens)
        moved_rev = []
        moved_env_len = 0
        remove_indices = set()
        max_env_total = 2 * ENV_VAR_LIMIT

        # Walk backwards over the trailing contiguous suffix of -I items only.
        for start_idx, end_idx, inc_dir in reversed(items):
            if inc_dir is None:
                continue
            if cur_len <= CMD_TARGET_LEN:
                break
            if ";" in inc_dir:
                break
            added_len = len(inc_dir) + (1 if moved_rev else 0)
            if moved_env_len + added_len > max_env_total:
                break

            moved_rev.append(inc_dir)
            moved_env_len += added_len
            for tok_i in range(start_idx, end_idx):
                cur_len -= len(tokens[tok_i]) + 1
                remove_indices.add(tok_i)

        if not moved_rev:
            return env_dict

        moved_dirs = list(reversed(moved_rev))
        new_tokens = [t for idx, t in enumerate(tokens) if idx not in remove_indices]
        new_content = " ".join(new_tokens) + "\n"

        # Split moved directories across CPATH and (if needed) C_INCLUDE_PATH /
        # CPLUS_INCLUDE_PATH so each variable stays under Windows limits while
        # preserving exact GCC search order: -I -> CPATH -> C(PLUS)_INCLUDE_PATH.
        cpath_dirs = []
        tail_dirs = []
        cpath_len = 0
        for d in moved_dirs:
            needed = len(d) + (1 if cpath_dirs else 0)
            if not tail_dirs and cpath_len + needed <= ENV_VAR_LIMIT:
                cpath_dirs.append(d)
                cpath_len += needed
            else:
                tail_dirs.append(d)

        sub_env = dict(env_dict)
        existing_cpath = _pop_env_ci(sub_env, "CPATH")
        sub_env["CPATH"] = _join_env_paths(cpath_dirs, existing_cpath)

        if tail_dirs:
            existing_c = _pop_env_ci(sub_env, "C_INCLUDE_PATH")
            existing_cpp = _pop_env_ci(sub_env, "CPLUS_INCLUDE_PATH")
            sub_env["C_INCLUDE_PATH"] = _join_env_paths(tail_dirs, existing_c)
            sub_env["CPLUS_INCLUDE_PATH"] = _join_env_paths(tail_dirs, existing_cpp)

        try:
            with open(tmp_path, "w", encoding="utf-8") as fp:
                fp.write(new_content)
        except OSError:
            return env_dict

        return sub_env

    _orig_spawn = env.get("SPAWN")
    _orig_pspawn = env.get("PSPAWN")

    if _orig_spawn:
        def _win_long_cmd_spawn(sh, escape, cmd, args, env_dict):
            try:
                sub_env = _rewrite_gcc_call(cmd, args, env_dict)
            except Exception:
                sub_env = env_dict
            return _orig_spawn(sh, escape, cmd, args, sub_env)

        env.Replace(SPAWN=_win_long_cmd_spawn)

    if _orig_pspawn:
        def _win_long_cmd_pspawn(sh, escape, cmd, args, env_dict, stdout, stderr):
            try:
                sub_env = _rewrite_gcc_call(cmd, args, env_dict)
            except Exception:
                sub_env = env_dict
            return _orig_pspawn(sh, escape, cmd, args, sub_env, stdout, stderr)

        env.Replace(PSPAWN=_win_long_cmd_pspawn)
