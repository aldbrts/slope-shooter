#!/bin/sh
# Pre-upload safety check. Scans what git would publish (tracked + staged + untracked-but-not-ignored files, and
# the commit history) for passwords, keys, tokens, private addresses, emails and oversized/binary files.
# Usage: ./scripts/check-secrets.sh          (exit code 1 if anything suspicious)
# Optional: make it run before every commit:  ln -s ../../scripts/check-secrets.sh .git/hooks/pre-commit
cd "$(git rev-parse --show-toplevel)" || exit 2
bad=0
files=$( { git ls-files; git ls-files --others --exclude-standard; } | grep -v '^third_party/' | sort -u )   # (third_party/ is vendored, public-domain code)
PAT='(BEGIN [A-Z ]*PRIVATE KEY|ghp_[A-Za-z0-9]{20,}|github_pat_|AKIA[0-9A-Z]{16}|xox[baprs]-[A-Za-z0-9-]{10,}|sk-[A-Za-z0-9]{20,}|api[_-]?key *[=:]|passw(or)?d *[=:] *[^ $"]|SLOPE_PASSWORD=[^$"])'
echo "== secret-looking text in files"
for f in $files; do [ -f "$f" ] || continue
  grep -Iq . "$f" 2>/dev/null || continue
  grep -InE "$PAT" "$f" | grep -v 'PAT=' | grep -v "^PAT=" | sed "s|^|$f:|" && bad=1
done
echo "== public IPs and email addresses in files"
for f in $files; do [ -f "$f" ] || continue; grep -Iq . "$f" 2>/dev/null || continue
  grep -InE '\b([0-9]{1,3}\.){3}[0-9]{1,3}\b|[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[a-z]{2,}' "$f" | grep -vE '127\.0\.0\.1|0\.0\.0\.0|1\.2\.3\.4|5\.6\.7\.8|YOUR\.SERVER|noreply@|check-secrets' | sed "s|^|$f:|" && bad=1
done
echo "== binaries and big files that would be published"
for f in $files; do [ -f "$f" ] || continue
  if ! grep -Iq . "$f" 2>/dev/null || [ "$(wc -c < "$f")" -gt 1000000 ]; then echo "$f ($(wc -c < "$f") bytes)"; bad=1; fi
done
echo "== history (all commits)"
git rev-list --all | while read c; do git grep -InE "$PAT|([0-9]{1,3}\.){3}[0-9]{1,3}:[0-9]{3,5}" "$c" -- . 2>/dev/null; done | cut -c1-150 | head -20 | grep . && bad=1
echo "== commit author addresses"
git log --all --format='%ae' | sort | uniq -c
[ "$bad" = 0 ] && echo "CLEAN" || echo "REVIEW THE ABOVE BEFORE PUSHING"
exit $bad
