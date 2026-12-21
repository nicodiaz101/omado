#!/usr/bin/env bash
set -euo pipefail

DRY_RUN=false
RUN_TESTS=true
VERSION=""

for arg in "$@"; do
    case "$arg" in
        --dry-run)
            DRY_RUN=true
            ;;
        --no-test)
            RUN_TESTS=false
            ;;
        -h|--help)
            cat <<'EOF'
Uso: ./scripts/release.sh [opciones] <X.Y.Z>

Opciones:
  --dry-run    Valida y muestra los cambios sin modificar archivos ni crear commits/tags
  --no-test    Omite la compilación y ctest local antes de etiquetar
  -h, --help   Muestra esta ayuda
EOF
            exit 0
            ;;
        -*)
            echo "Error: opción desconocida: $arg" >&2
            exit 1
            ;;
        *)
            if [ -n "$VERSION" ]; then
                echo "Error: solo se acepta una versión." >&2
                exit 1
            fi
            VERSION="$arg"
            ;;
    esac
done

VERSION="${VERSION#v}"
if [ -z "$VERSION" ] || ! [[ "$VERSION" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]]; then
    echo "Error: versión inválida '${VERSION}'. Usa formato SemVer X.Y.Z (ej. 2.0.3)." >&2
    exit 1
fi

TAG="v${VERSION}"
REPO_ROOT="$(git rev-parse --show-toplevel)"
cd "$REPO_ROOT"

CURRENT_BRANCH="$(git rev-parse --abbrev-ref HEAD)"
if [ "$CURRENT_BRANCH" != "master" ] && [ "$CURRENT_BRANCH" != "main" ]; then
    echo "Aviso: estás en la rama '${CURRENT_BRANCH}', no en master/main."
    if ! $DRY_RUN; then
        read -r -p "¿Continuar igualmente? [y/N] " REPLY
        if [[ ! "$REPLY" =~ ^[Yy]$ ]]; then
            echo "Cancelado."
            exit 1
        fi
    fi
fi

if ! $DRY_RUN; then
    if [ -n "$(git status --porcelain)" ]; then
        echo "Error: el árbol de trabajo tiene cambios sin commitear." >&2
        git status --short >&2
        exit 1
    fi
fi

if git rev-parse -q --verify "refs/tags/${TAG}" >/dev/null; then
    echo "Error: el tag local ${TAG} ya existe." >&2
    exit 1
fi

FILES=(
    "CMakeLists.txt"
    "src/main.cpp"
    "PKGBUILD"
    "install.sh"
    "uninstall.sh"
)

for f in "${FILES[@]}"; do
    if [ ! -f "$f" ]; then
        echo "Error: archivo requerido no encontrado: $f" >&2
        exit 1
    fi
done

apply_version_bump() {
    local base_dir="$1"
    sed -i -E "s|(project\(omado VERSION )[0-9]+\.[0-9]+\.[0-9]+( LANGUAGES CXX\))|\1${VERSION}\2|" "${base_dir}/CMakeLists.txt"
    sed -i -E "s|(OmaDo v)[0-9]+\.[0-9]+\.[0-9]+|\1${VERSION}|g" "${base_dir}/src/main.cpp"
    sed -i -E "s|(setApplicationVersion\(\")[0-9]+\.[0-9]+\.[0-9]+(\"\))|\1${VERSION}\2|g" "${base_dir}/src/main.cpp"
    sed -i -E "s|^(pkgver=)[0-9]+\.[0-9]+\.[0-9]+|\1${VERSION}|" "${base_dir}/PKGBUILD"
    sed -i -E "s|(printf \")[0-9]+\.[0-9]+\.[0-9]+(\.r%s\.%s\")|\1${VERSION}\2|" "${base_dir}/PKGBUILD"
    sed -i -E "s|^(VERSION=\")[0-9]+\.[0-9]+\.[0-9]+(\")|\1${VERSION}\2|" "${base_dir}/install.sh"
    sed -i -E "s|^(VERSION=\")[0-9]+\.[0-9]+\.[0-9]+(\")|\1${VERSION}\2|" "${base_dir}/uninstall.sh"
}

if $DRY_RUN; then
    TMP_DIR="$(mktemp -d)"
    trap 'rm -rf "$TMP_DIR"' EXIT
    mkdir -p "${TMP_DIR}/src"
    cp CMakeLists.txt PKGBUILD install.sh uninstall.sh "${TMP_DIR}/"
    cp src/main.cpp "${TMP_DIR}/src/"
    apply_version_bump "$TMP_DIR"
    echo "==> [dry-run] Cambios propuestos para ${TAG} (no se modificó ningún archivo):"
    for f in "${FILES[@]}"; do
        diff -u "$f" "${TMP_DIR}/${f}" || true
    done
    echo "==> [dry-run] Pasos siguientes en ejecución real: build + ctest, commit 'release: ${TAG}', tag anotado '${TAG}', confirmación antes de git push."
    exit 0
fi

if git ls-remote --tags origin "refs/tags/${TAG}" 2>/dev/null | grep -q "${TAG}"; then
    echo "Error: el tag remoto ${TAG} ya existe en origin." >&2
    exit 1
fi

apply_version_bump "$REPO_ROOT"

if $RUN_TESTS; then
    echo "==> Compilando y ejecutando pruebas..."
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
    cmake --build build
    TEST_HOME="$(mktemp -d)"
    trap 'rm -rf "$TEST_HOME"' EXIT
    env HOME="$TEST_HOME" dbus-run-session -- env QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
fi

echo "==> Resumen de cambios:"
git diff -- "${FILES[@]}"

git add -- "${FILES[@]}"
if ! git diff --cached --quiet; then
    git commit -m "release: ${TAG}"
else
    echo "Aviso: la versión ${VERSION} ya estaba aplicada en los archivos; se omite el commit vacío."
fi

git tag -a "$TAG" -m "Release ${TAG}"
echo "✓ Tag anotado ${TAG} creado localmente."

read -r -p "¿Hacer push de '${CURRENT_BRANCH}' y '${TAG}' a origin para disparar GitHub Release (draft)? [y/N] " PUSH_REPLY
if [[ "$PUSH_REPLY" =~ ^[Yy]$ ]]; then
    git push origin "$CURRENT_BRANCH" "$TAG"
    echo "✓ Push completado. Revisa el borrador en GitHub Releases para añadir notas/GIFs y publicar."
else
    echo "Push omitido. Cuando estés listo:"
    echo "  git push origin ${CURRENT_BRANCH} ${TAG}"
fi
