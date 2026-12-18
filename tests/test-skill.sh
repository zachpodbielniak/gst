#!/usr/bin/env bash
# test-skill.sh - checks for the /gst agent skill (skills/gst)
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The house checks of the agent-skills layout, plus checks against the
# built tree so the skill cannot drift from the code:
#
#   1. SKILL.md has YAML frontmatter on line one with `name: gst` and a
#      non-empty description, a `# ` title and the sections When to Use,
#      Prerequisites, Instructions, Output Format, Examples, Constraints.
#   2. Only references/ (kebab-case .md) and templates/ (NAME.EXT.template)
#      exist below the skill.
#   3. Sizes: SKILL.md <= 500 lines, references <= 200, templates <= 100.
#   4. Every relative Markdown link resolves.
#   5. Shell templates are ShellCheck-clean (when shellcheck is installed).
#   6. Every `gstctl WORD` the skill names is a command of the built
#      gstctl (`gstctl help --names`).
#   7. The YAML template parses (yq), the C config template compiles with
#      the tree's headers, and the module template compiles.
#
# Usage: tests/test-skill.sh [BUILD_DIR]   (default build/release)
# Example: bash tests/test-skill.sh build/debug

set -o nounset -o pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." >/dev/null && pwd)"
skill="${root}/skills/gst"
build="${1:-build/release}"
[[ "${build}" = /* ]] || build="${root}/${build}"
failures=0

fail () {
	echo "FAIL: $*"
	failures=$((failures + 1))
}

pass () {
	echo "ok: $*"
}

# 1. Frontmatter and sections.
if [[ "$(head -n 1 "${skill}/SKILL.md")" != "---" ]]
then
	fail "SKILL.md does not start with YAML frontmatter"
fi
grep -q '^name: gst$' "${skill}/SKILL.md" || fail "SKILL.md: name is not gst"
grep -q '^description: ' "${skill}/SKILL.md" || fail "SKILL.md: no description"
grep -q '^# Skill: gst$' "${skill}/SKILL.md" || fail "SKILL.md: no '# Skill: gst' title"
for section in 'When to Use' 'Prerequisites' 'Instructions' 'Output Format' 'Examples' 'Constraints'
do
	grep -q "^## ${section}\$" "${skill}/SKILL.md" || fail "SKILL.md: no '## ${section}'"
done
pass "frontmatter and sections"

# 2. Layout.
while IFS= read -r -d '' path
do
	rel="${path#"${skill}"/}"
	case "${rel}" in
		SKILL.md) ;;
		references/*.md)
			[[ "$(basename "${rel}" .md)" =~ ^[a-z0-9]+(-[a-z0-9]+)*$ ]] \
				|| fail "${rel}: not kebab-case" ;;
		templates/*.template)
			[[ "$(basename "${rel}")" =~ ^[a-z0-9.-]+\.[a-z]+\.template$ ]] \
				|| fail "${rel}: not NAME.EXT.template" ;;
		*) fail "${rel}: unexpected file" ;;
	esac
done < <(find "${skill}" -type f -print0)
pass "layout"

# 3. Sizes.
check_size () {
	local file="${1}"
	local limit="${2}"
	local lines

	lines="$(wc -l < "${file}")"
	if [[ "${lines}" -gt "${limit}" ]]
	then
		fail "${file#"${root}"/}: ${lines} lines (limit ${limit})"
	fi
}
check_size "${skill}/SKILL.md" 500
for f in "${skill}"/references/*.md; do check_size "${f}" 200; done
for f in "${skill}"/templates/*.template; do check_size "${f}" 100; done
pass "sizes"

# 4. Relative links resolve (outside fenced code).
for file in "${skill}/SKILL.md" "${skill}"/references/*.md
do
	dir="$(dirname "${file}")"
	while IFS= read -r target
	do
		[[ -e "${dir}/${target}" ]] || fail "${file#"${root}"/}: broken link ${target}"
	done < <(awk '/^```/{fence=!fence; next} !fence' "${file}" \
		| grep -o '](\([^)#]*\)' | sed 's/^](//' | grep -v '^[a-z]*:' | grep -v '^$')
done
pass "links"

# 5. ShellCheck.
if command -v shellcheck >/dev/null 2>&1
then
	for t in "${skill}"/templates/*.sh.template
	do
		shellcheck --shell=bash "${t}" || fail "${t#"${root}"/}: shellcheck"
	done
	pass "shellcheck"
else
	echo "skip: shellcheck not installed"
fi

# 6. Every gstctl command the skill names exists: in code only (fenced
#    blocks, inline `code`, templates), the first word after gstctl and its
#    options.
code_text () {
	local file

	for file in "${skill}/SKILL.md" "${skill}"/references/*.md
	do
		awk '/^```/{fence=!fence; next} fence' "${file}"
		# shellcheck disable=SC2016
		grep -o '`[^`]*`' "${file}" | tr -d '`'
	done
	cat "${skill}"/templates/*.template
}

if [[ -x "${build}/gstctl" ]]
then
	names="$(LD_LIBRARY_PATH="${build}" "${build}/gstctl" help --names)"
	while IFS= read -r word
	do
		grep -qx -- "${word}" <<< "${names}" || fail "the skill names 'gstctl ${word}', which does not exist"
	done < <(code_text | awk '
		{
			for (i = 1; i <= NF; i++) {
				if ($i != "gstctl")
					continue
				for (j = i + 1; j <= NF; j++) {
					if ($j ~ /^-[iST]$/) { j++; continue }
					if ($j ~ /^-/) continue
					break
				}
				if (j <= NF && $j ~ /^[a-z][a-z-]*$/)
					print $j
			}
		}' | sort -u)
	pass "gstctl commands"
else
	echo "skip: ${build}/gstctl not built"
fi

# 7. Templates: YAML parses, C config and module compile.
if command -v yq >/dev/null 2>&1
then
	yq '.' "${skill}/templates/config.yaml.template" >/dev/null || fail "config.yaml.template does not parse"
	pass "yaml template"
fi
work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT
mkdir -p "${work}/modules/hello"
ln -s "${root}/src" "${work}/src"
cp "${skill}/templates/module.c.template" "${work}/modules/hello/gst-hello-module.c"
# shellcheck disable=SC2046
if ! gcc -std=gnu89 -Wall -Wextra -Werror -Wno-unused-parameter -fPIC -c \
	-I"${root}/src" -I"${build}" $(pkg-config --cflags glib-2.0 gobject-2.0 gmodule-2.0 gio-2.0 json-glib-1.0 x11 xft fontconfig yaml-0.1 pango harfbuzz) \
	-o "${work}/hello.o" "${work}/modules/hello/gst-hello-module.c"
then
	fail "module.c.template does not compile"
fi
mkdir -p "${work}/include"
ln -s "${root}/src" "${work}/include/gst"
cp "${skill}/templates/config.c.template" "${work}/config.c"
# shellcheck disable=SC2046
if ! gcc -std=gnu89 -Wall -Wextra -Werror -Wno-unused-parameter -fPIC -c \
	-I"${work}/include" -I"${root}/src" -I"${root}/deps/yaml-glib/src" -I"${build}" \
	$(pkg-config --cflags glib-2.0 gobject-2.0 gmodule-2.0 gio-2.0 json-glib-1.0 x11 xft fontconfig yaml-0.1 pango harfbuzz) \
	-o "${work}/config.o" "${work}/config.c"
then
	fail "config.c.template does not compile"
fi
pass "templates compile"

if [[ "${failures}" -gt 0 ]]
then
	echo "${failures} skill check(s) failed"
	exit 1
fi
echo "skill checks passed"
