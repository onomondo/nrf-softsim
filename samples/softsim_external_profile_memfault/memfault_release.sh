#!/usr/bin/env bash
# Build, upload and deploy Memfault releases of this sample for every board.
#
# Usage:
#   memfault_release.sh [release] [--version X] [--deploy COHORT] [options]
#       build + upload (+ deploy). The default when no command is given.
#   memfault_release.sh build [--version X] [options]
#       build and archive only; nothing is sent to Memfault
#   memfault_release.sh upload [--version X] [--deploy COHORT] [options]
#       upload already-built artifacts from memfault_releases/ (no build).
#       Without --version: each board's version from the last build (latest.env)
#   memfault_release.sh deploy --version X --cohort COHORT
#       activate an uploaded release for a cohort (no build, no upload)
#
# Options:
#   --version X     fixed version for all boards (one Memfault release holding
#                   one payload per hardware version). Without it, each board
#                   reports prefix+build-ID (one release per board).
#   --deploy COHORT after uploading, activate the release(s) for COHORT
#   --cohort COHORT same as --deploy (reads better with the deploy command)
#   --pristine      clean rebuild (west build -p always) instead of incremental
#   --no-upload     same as the build command (kept for compatibility)
#   --force         rebuild/upload a version that was already uploaded
#   --board X       only this board (repeatable): dk, thingy91x. Default: all
#
# Memfault org/project slugs come from MEMFAULT_ORG / MEMFAULT_PROJECT, or from
# memfault-release.env next to this script (keep it out of git). Credentials
# come from the fish alias `memf` (memfault --email ... --password ...).
#
# Outputs, under <west workspace>/memfault_releases/:
#   <version>/<hw_version>/   zephyr.elf, zephyr.signed.bin, release.env, uploaded
#   releases.log              one line per board build/upload and per deploy
#   latest.env                <BOARD>_VERSION etc. from the last build

set -euo pipefail

NCS_VERSION="v3.4.1"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SAMPLE_DIR="$SCRIPT_DIR"

# name | west board | build dir (relative to workspace) | extra cmake args
BOARDS=(
	"dk|nrf9151dk/nrf9151/ns|build_memfault|"
	"thingy91x|thingy91x/nrf9151/ns|build_memfault_thingy91x|-Dmcuboot_CONFIG_FW_INFO_FIRMWARE_VERSION=3 -Dmcuboot_s1_variant_CONFIG_FW_INFO_FIRMWARE_VERSION=3"
)
# Thingy:91 X: MCUboot runs under B0, which boots the S0/S1 copy with the
# higher FW_INFO version. Version 3 is the MCUboot with the fixed image-1 size
# (0xc0000); devices updated in the field already run it, so never go below 3.
# Memfault, its key file and MCUboot (with mcuboot-partitions.overlay on the DK)
# come from the sample's sysbuild toggles; releases never carry modem tracing.
FEATURE_ARGS="-DSB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT=y -DSB_CONFIG_SOFTSIM_SAMPLE_MODEM_TRACE=n"

usage() { sed -n '2,35p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

# --- Arguments ---------------------------------------------------------------
COMMAND="release"
case "${1:-}" in
release | build | upload | deploy) COMMAND="$1"; shift ;;
esac
ORIG_ARGS=("$@") # for re-running inside the toolchain

PRISTINE=0 FORCE=0 SELECTED=() RELEASE_VERSION="" DEPLOY_COHORT=""
need_value() { [[ $# -ge 2 && -n "$2" && "$2" != --* ]] || { echo "$1 needs a value" >&2; exit 2; }; }
while [[ $# -gt 0 ]]; do
	case "$1" in
	--version) need_value "$@"; RELEASE_VERSION="$2"; shift ;;
	--deploy | --cohort) need_value "$@"; DEPLOY_COHORT="$2"; shift ;;
	--pristine) PRISTINE=1 ;;
	--no-upload)
		[[ "$COMMAND" == "release" || "$COMMAND" == "build" ]] ||
			{ echo "--no-upload only applies to release/build" >&2; exit 2; }
		COMMAND="build" ;;
	--force) FORCE=1 ;;
	--board) need_value "$@"; SELECTED+=("$2"); shift ;;
	-h | --help) usage; exit 0 ;;
	*) echo "Unknown argument: $1 (see --help)" >&2; exit 2 ;;
	esac
	shift
done

if [[ -n "$RELEASE_VERSION" && ! "$RELEASE_VERSION" =~ ^[0-9A-Za-z][0-9A-Za-z.+_-]*$ ]]; then
	echo "Invalid --version '$RELEASE_VERSION' (use e.g. 0.0.3 or 1.2.0-rc1)" >&2
	exit 2
fi
if [[ ${#SELECTED[@]} -gt 0 ]]; then
	for b in "${SELECTED[@]}"; do
		known=0
		for entry in "${BOARDS[@]}"; do [[ "${entry%%|*}" == "$b" ]] && known=1; done
		[[ $known -eq 1 ]] || { echo "Unknown board '$b'" >&2; exit 2; }
	done
fi
case "$COMMAND" in
build)
	[[ -z "$DEPLOY_COHORT" ]] || { echo "build does not upload, so it cannot --deploy" >&2; exit 2; } ;;
deploy)
	[[ -n "$RELEASE_VERSION" && -n "$DEPLOY_COHORT" ]] ||
		{ echo "deploy needs --version X and --cohort COHORT" >&2; exit 2; }
	[[ $PRISTINE -eq 0 && ${#SELECTED[@]} -eq 0 ]] ||
		{ echo "deploy releases a version for all boards; --pristine/--board do not apply" >&2; exit 2; } ;;
upload)
	[[ $PRISTINE -eq 0 ]] || { echo "upload does not build; --pristine does not apply" >&2; exit 2; } ;;
esac

# --- Toolchain (only the build needs it) ---------------------------------------
if [[ "$COMMAND" == "release" || "$COMMAND" == "build" ]]; then
	if [[ -z "${MEMFAULT_RELEASE_IN_TOOLCHAIN:-}" ]]; then
		export MEMFAULT_RELEASE_IN_TOOLCHAIN=1
		exec nrfutil toolchain-manager launch --ncs-version "$NCS_VERSION" -- \
			bash "${BASH_SOURCE[0]}" "$COMMAND" "${ORIG_ARGS[@]+"${ORIG_ARGS[@]}"}"
	fi
	# Toolchain entries first, like nrfshell does
	TC_PATH="$(tr ':' '\n' <<<"$PATH" | grep '^/opt/nordic/ncs/toolchains/' | paste -sd: -)"
	REST_PATH="$(tr ':' '\n' <<<"$PATH" | grep -v '^/opt/nordic/ncs/toolchains/' | paste -sd: -)"
	export PATH="${TC_PATH:+$TC_PATH:}$REST_PATH"
fi

# West workspace = nearest parent directory holding .west/
WORKSPACE="$SCRIPT_DIR"
while [[ "$WORKSPACE" != "/" && ! -d "$WORKSPACE/.west" ]]; do WORKSPACE="$(dirname "$WORKSPACE")"; done
[[ -d "$WORKSPACE/.west" ]] || { echo "No west workspace above $SCRIPT_DIR" >&2; exit 1; }
OUT="$WORKSPACE/memfault_releases"
LOG="$OUT/releases.log"
mkdir -p "$OUT"

# A fixed version that is already uploaded must not be rebuilt or re-uploaded:
# devices on it would never see the update, and the archive would no longer
# match what Memfault holds.
if [[ -n "$RELEASE_VERSION" && $FORCE -eq 0 ]] &&
	[[ "$COMMAND" == "release" || "$COMMAND" == "build" ]] &&
	compgen -G "$OUT/$RELEASE_VERSION/*/uploaded" >/dev/null; then
	echo "Version $RELEASE_VERSION was already uploaded (see $OUT/$RELEASE_VERSION/)." >&2
	echo "Pick a new --version, or pass --force to rebuild under it anyway." >&2
	exit 2
fi

if [[ "$COMMAND" != "build" ]]; then
	if [[ -f "$SCRIPT_DIR/memfault-release.env" ]]; then
		# shellcheck disable=SC1091
		source "$SCRIPT_DIR/memfault-release.env"
	fi
	if [[ -z "${MEMFAULT_ORG:-}" || -z "${MEMFAULT_PROJECT:-}" ]]; then
		echo "Set MEMFAULT_ORG and MEMFAULT_PROJECT (env or $SCRIPT_DIR/memfault-release.env)." >&2
		exit 2
	fi
fi

GIT_REV="$(git -C "$SAMPLE_DIR" describe --always --dirty 2>/dev/null || echo unknown)"
# describe --dirty ignores untracked files; a new, uncommitted sample is still "dirty"
if [[ "$GIT_REV" != *-dirty && -n "$(git -C "$SAMPLE_DIR" status --porcelain -- . 2>/dev/null)" ]]; then
	GIT_REV="$GIT_REV-dirty"
fi
RUN_TS="$(date -u +%Y-%m-%dT%H:%M:%SZ)"

memf() {
	# The alias lives in fish; pass arguments through untouched. The -- stops
	# fish from parsing a leading --org (etc.) as one of its own options.
	fish -c 'memf $argv' -- "$@"
}

kconfig() { # kconfig <.config> <SYMBOL> -> value without quotes
	sed -n "s/^CONFIG_$2=//p" "$1" | sed 's/^"\(.*\)"$/\1/'
}

envval() { # envval <file> <KEY>
	sed -n "s/^$2=//p" "$1" | head -1
}

selected() { # selected <board name>
	[[ ${#SELECTED[@]} -eq 0 || " ${SELECTED[*]} " =~ " $1 " ]]
}

board_var() { tr '[:lower:]' '[:upper:]' <<<"$1"; }

# --- build: one board -> archive dir in $REL, version in $VERSION ------------
build_board() {
	local name="$1" board="$2" build_dir="$3" extra="$4"

	# Fixed version via a Kconfig fragment. EXTRA_CONF_FILE is passed on every
	# run, so a later run without --version drops it again. The fragment must
	# not sit in the build dir: Zephyr merges every *.conf in the build dir
	# root into sysbuild, and --pristine deletes the build dir before CMake
	# reads the fragment.
	local conf_files="" # memfault-key.conf is added by sysbuild.cmake
	local frag="$OUT/.fragments/$name-version.conf"
	rm -rf "$WORKSPACE/$build_dir/memfault-release-version.conf" \
		"$WORKSPACE/$build_dir/memfault_release" # old locations
	if [[ -n "$RELEASE_VERSION" ]]; then
		mkdir -p "$(dirname "$frag")"
		printf 'CONFIG_MEMFAULT_NCS_FW_VERSION_STATIC=y\nCONFIG_MEMFAULT_NCS_FW_VERSION="%s"\n' \
			"$RELEASE_VERSION" >"$frag"
		conf_files="$frag"
	else
		rm -f "$frag"
	fi

	echo
	echo "=== [$name] building $board -> $build_dir"
	local pristine_arg=(-p auto)
	[[ $PRISTINE -eq 1 ]] && pristine_arg=(-p always)
	# shellcheck disable=SC2086
	west build --sysbuild "${pristine_arg[@]}" -b "$board" "$SAMPLE_DIR" \
		-d "$WORKSPACE/$build_dir" -- "-DEXTRA_CONF_FILE=$conf_files" $FEATURE_ARGS $extra

	local app="$WORKSPACE/$build_dir/$(basename "$SAMPLE_DIR")"
	local cfg="$app/zephyr/.config"
	local hw sw_type readelf build_id
	hw="$(kconfig "$cfg" MEMFAULT_NCS_HW_VERSION)"
	sw_type="$(kconfig "$cfg" MEMFAULT_NCS_FW_TYPE)"
	readelf="$(sed -n 's/^CMAKE_READELF:FILEPATH=//p' "$app/CMakeCache.txt")"
	build_id="$("$readelf" -n "$app/zephyr/zephyr.elf" | sed -n 's/.*Build ID: *//p')"
	if [[ "$(kconfig "$cfg" MEMFAULT_NCS_FW_VERSION_STATIC)" == "y" ]]; then
		VERSION="$(kconfig "$cfg" MEMFAULT_NCS_FW_VERSION)"
	else
		# Mirrors memfault_integration.c: prefix + first 6 hex chars of the GNU build ID
		VERSION="$(kconfig "$cfg" MEMFAULT_NCS_FW_VERSION_PREFIX)${build_id:0:6}"
	fi
	if [[ -n "$RELEASE_VERSION" && "$VERSION" != "$RELEASE_VERSION" ]]; then
		echo "=== [$name] build reports '$VERSION', expected '$RELEASE_VERSION'; aborting" >&2
		exit 1
	fi
	echo "=== [$name] hw=$hw type=$sw_type version=$VERSION"

	REL="$OUT/$VERSION/$hw"
	mkdir -p "$REL"
	# A different binary under the same version has not been uploaded yet; an
	# identical rebuild (same build ID) keeps its upload record.
	if [[ -f "$REL/release.env" && "$(envval "$REL/release.env" BUILD_ID)" != "$build_id" ]]; then
		rm -f "$REL/uploaded"
	fi
	cp "$app/zephyr/zephyr.elf" "$app/zephyr/zephyr.signed.bin" "$REL/"
	cat >"$REL/release.env" <<EOF
BOARD_NAME=$name
BOARD=$board
HW_VERSION=$hw
SOFTWARE_TYPE=$sw_type
SOFTWARE_VERSION=$VERSION
BUILD_ID=$build_id
GIT_REV=$GIT_REV
BUILT_AT=$RUN_TS
EOF
	log_board "$REL" built
}

# --- upload: one archive dir --------------------------------------------------
upload_dir() {
	local rel="$1" name hw sw_type version
	name="$(envval "$rel/release.env" BOARD_NAME)"
	hw="$(envval "$rel/release.env" HW_VERSION)"
	sw_type="$(envval "$rel/release.env" SOFTWARE_TYPE)"
	version="$(envval "$rel/release.env" SOFTWARE_VERSION)"

	if [[ -f "$rel/uploaded" && $FORCE -eq 0 ]]; then
		echo "=== [$name] $version already uploaded ($(cat "$rel/uploaded")); skipping (--force to redo)"
		log_board "$rel" skipped-already-uploaded
	else
		echo "=== [$name] uploading symbols ($version, $hw)"
		memf --org "$MEMFAULT_ORG" --project "$MEMFAULT_PROJECT" \
			upload-mcu-symbols "$rel/zephyr.elf"
		echo "=== [$name] uploading OTA payload ($version, $hw)"
		memf --org "$MEMFAULT_ORG" --project "$MEMFAULT_PROJECT" \
			upload-ota-payload --hardware-version "$hw" --software-type "$sw_type" \
			--software-version "$version" "$rel/zephyr.signed.bin"
		date -u +%Y-%m-%dT%H:%M:%SZ >"$rel/uploaded"
		log_board "$rel" uploaded
	fi
	[[ " ${DEPLOY_VERSIONS[*]-} " =~ " $version " ]] || DEPLOY_VERSIONS+=("$version")
}

log_board() { # log_board <archive dir> <status>
	local rel="$1" status="$2" e="$1/release.env" var
	printf '%s board=%s hw=%s type=%s version=%s build_id=%s git=%s status=%s\n' \
		"$RUN_TS" "$(envval "$e" BOARD_NAME)" "$(envval "$e" HW_VERSION)" \
		"$(envval "$e" SOFTWARE_TYPE)" "$(envval "$e" SOFTWARE_VERSION)" \
		"$(envval "$e" BUILD_ID)" "$(envval "$e" GIT_REV)" "$status" >>"$LOG"
	# Keep latest.env's status current when it describes this build
	var="$(board_var "$(envval "$e" BOARD_NAME)")"
	if [[ -f "$OUT/latest.env" ]] && grep -qx "${var}_DIR=$rel" "$OUT/latest.env"; then
		sed -i '' "s/^${var}_STATUS=.*/${var}_STATUS=$status/" "$OUT/latest.env"
	fi
}

deploy_version() { # deploy_version <version>
	echo
	echo "=== deploying $1 to cohort '$DEPLOY_COHORT'"
	memf --org "$MEMFAULT_ORG" --project "$MEMFAULT_PROJECT" \
		deploy-release --release-version "$1" --cohort "$DEPLOY_COHORT"
	printf '%s deploy version=%s cohort=%s git=%s status=deployed\n' \
		"$RUN_TS" "$1" "$DEPLOY_COHORT" "$GIT_REV" >>"$LOG"
}

DEPLOY_VERSIONS=()
REL_DIRS=()

# --- deploy only ----------------------------------------------------------------
if [[ "$COMMAND" == "deploy" ]]; then
	if ! compgen -G "$OUT/$RELEASE_VERSION/*/uploaded" >/dev/null; then
		echo "Note: no local upload record for $RELEASE_VERSION; deploying anyway (Memfault decides)."
	fi
	deploy_version "$RELEASE_VERSION"
	exit 0
fi

# --- build ------------------------------------------------------------------------
if [[ "$COMMAND" == "release" || "$COMMAND" == "build" ]]; then
	LATEST="$OUT/latest.env.tmp"
	{
		echo "RUN_TS=$RUN_TS"
		echo "GIT_REV=$GIT_REV"
		echo "RELEASE_VERSION=$RELEASE_VERSION"
	} >"$LATEST"
	for entry in "${BOARDS[@]}"; do
		IFS='|' read -r name board build_dir extra <<<"$entry"
		selected "$name" || continue
		build_board "$name" "$board" "$build_dir" "$extra"
		REL_DIRS+=("$REL")
		var="$(board_var "$name")"
		{
			echo "${var}_VERSION=$VERSION"
			echo "${var}_HW_VERSION=$(envval "$REL/release.env" HW_VERSION)"
			echo "${var}_SOFTWARE_TYPE=$(envval "$REL/release.env" SOFTWARE_TYPE)"
			echo "${var}_BUILD_ID=$(envval "$REL/release.env" BUILD_ID)"
			echo "${var}_DIR=$REL"
			echo "${var}_STATUS=built"
		} >>"$LATEST"
	done
	mv "$LATEST" "$OUT/latest.env"
fi

# --- upload only: find the archived artifacts ---------------------------------
if [[ "$COMMAND" == "upload" ]]; then
	for entry in "${BOARDS[@]}"; do
		IFS='|' read -r name board _ _ <<<"$entry"
		selected "$name" || continue
		if [[ -n "$RELEASE_VERSION" ]]; then
			version="$RELEASE_VERSION"
		else
			version="$( [[ -f "$OUT/latest.env" ]] && envval "$OUT/latest.env" "$(board_var "$name")_VERSION" || true)"
			if [[ -z "$version" ]]; then
				if [[ ${#SELECTED[@]} -gt 0 ]]; then
					echo "No build of '$name' in latest.env; pass --version" >&2
					exit 2
				fi
				echo "=== [$name] not in the last build (latest.env); skipping"
				continue
			fi
		fi
		rel=""
		for e in "$OUT/$version"/*/release.env; do
			[[ -f "$e" ]] || continue
			if [[ "$(envval "$e" BOARD_NAME)" == "$name" ]]; then
				rel="$(dirname "$e")"
			elif [[ -z "$(envval "$e" BOARD_NAME)" && "$(envval "$e" BOARD)" == "$board" ]]; then
				# Archive from an older script version: add the missing field
				echo "BOARD_NAME=$name" >>"$e"
				rel="$(dirname "$e")"
			fi
		done
		if [[ -z "$rel" ]]; then
			if [[ ${#SELECTED[@]} -gt 0 ]]; then
				echo "No archived build of '$name' for version $version in $OUT/$version/" >&2
				exit 2
			fi
			echo "=== [$name] no archived build for $version; skipping"
			continue
		fi
		REL_DIRS+=("$rel")
	done
	[[ ${#REL_DIRS[@]} -gt 0 ]] || { echo "Nothing to upload" >&2; exit 2; }
fi

# --- upload + deploy ----------------------------------------------------------------
if [[ "$COMMAND" == "release" || "$COMMAND" == "upload" ]]; then
	echo
	for rel in "${REL_DIRS[@]}"; do
		upload_dir "$rel"
	done
	# Runs only after every board uploaded (set -e stops on any failure).
	if [[ -n "$DEPLOY_COHORT" ]]; then
		for v in "${DEPLOY_VERSIONS[@]}"; do
			deploy_version "$v"
		done
	fi
fi

if [[ "$COMMAND" != "upload" ]]; then
	echo
	echo "=== Summary ($OUT/latest.env)"
	cat "$OUT/latest.env"
fi
