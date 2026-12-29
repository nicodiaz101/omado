#!/usr/bin/env bash
set -e

VERSION="3.0.0"

GREEN='\033[0;32m'
BLUE='\033[0;34m'
YELLOW='\033[1;33m'
RED='\033[0;31m'
NC='\033[0m'

echo -e "${BLUE}=======================================${NC}"
echo -e "${BLUE}       OmaDo Easy Installer v${VERSION}       ${NC}"
echo -e "${BLUE}=======================================${NC}"

# Check for required tools
MISSING_DEPS=()
for dep in cmake g++ git; do
    if ! command -v $dep &> /dev/null; then
        MISSING_DEPS+=($dep)
    fi
done

if [ ${#MISSING_DEPS[@]} -ne 0 ]; then
    echo -e "${YELLOW}Faltan dependencias para compilar: ${MISSING_DEPS[*]}${NC}"
    if command -v pacman &> /dev/null; then
        echo -e "${BLUE}Instalando dependencias con pacman...${NC}"
        sudo pacman -S --needed --noconfirm cmake gcc git qt6-base qt6-declarative qt6-svg qtkeychain-qt6 openssl qrencode
    else
        echo -e "${RED}Por favor instalá las dependencias necesarias antes de continuar.${NC}"
        exit 1
    fi
fi

# Build
echo -e "\n${GREEN}==>${NC} Compilando OmaDo v${VERSION}..."
mkdir -p build
cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build . -j$(nproc)

# Install
echo -e "\n${GREEN}==>${NC} Instalando en el sistema..."
if [ "$EUID" -eq 0 ]; then
    cmake --install . --prefix /usr/local
    mkdir -p /etc/systemd/user
    cp ../systemd/omado.service /etc/systemd/user/omado.service 2>/dev/null || true
    sed -i "s|ExecStart=/usr/bin/omado|ExecStart=/usr/local/bin/omado|" /etc/systemd/user/omado.service 2>/dev/null || true
    sed -i "s|Exec=/usr/bin/omado|Exec=/usr/local/bin/omado|" /usr/local/share/dbus-1/services/io.omarchy.OmaDo.service 2>/dev/null || true
    rm -f /etc/xdg/autostart/omado-daemon.desktop
    rm -f /usr/share/applications/omado-daemon.desktop
    rm -f /usr/local/share/applications/omado-daemon.desktop
else
    cmake --install . --prefix "$HOME/.local"
    # Ensure local data directory and systemd user service directory exist
    mkdir -p "$HOME/.local/share/omacom-io"
    mkdir -p "$HOME/.config/systemd/user"
    mkdir -p "$HOME/.local/share/dbus-1/services"
    cp ../systemd/omado.service "$HOME/.config/systemd/user/" 2>/dev/null || true
    cp ../dbus/io.omarchy.OmaDo.service "$HOME/.local/share/dbus-1/services/" 2>/dev/null || true
    if [ -f "$HOME/.local/bin/omado" ]; then
        sed -i "s|ExecStart=/usr/bin/omado|ExecStart=$HOME/.local/bin/omado|" "$HOME/.config/systemd/user/omado.service" 2>/dev/null || true
        sed -i "s|Exec=/usr/bin/omado|Exec=$HOME/.local/bin/omado|" "$HOME/.local/share/dbus-1/services/io.omarchy.OmaDo.service" 2>/dev/null || true
        sed -i "s|Exec=omado|Exec=$HOME/.local/bin/omado|g" "$HOME/.local/share/applications/omado.desktop" 2>/dev/null || true
    fi
    # Clean up obsolete desktop autostart entry in favor of systemd user service
    rm -f "$HOME/.config/autostart/omado-daemon.desktop"
    rm -f "$HOME/.local/share/applications/omado-daemon.desktop"

    # Reload and start systemd user service
    if command -v systemctl &> /dev/null; then
        systemctl --user daemon-reload 2>/dev/null || true
        systemctl --user enable --now omado.service 2>/dev/null || true
        echo -e "${GREEN}✓ Servicio systemd de usuario (omado.service) activado.${NC}"
    fi

    # Optional LAN firewall rules for OmaDo v3 P2P mesh (47831/tcp) if ufw is active
    if command -v ufw &> /dev/null && [ -f /etc/ufw/ufw.conf ] \
       && grep -Eqi '^[[:space:]]*ENABLED[[:space:]]*=[[:space:]]*yes' /etc/ufw/ufw.conf 2>/dev/null \
       && ! grep -Eq -- '-A[[:space:]]+ufw-user-input.*-p[[:space:]]+tcp.*--dports?[[:space:]]+[^[:space:]]*47831.*-j[[:space:]]+ACCEPT' /etc/ufw/user.rules 2>/dev/null; then
        echo -e "${YELLOW}ℹ Se detectó UFW activo sin regla para OmaDo Mesh (puerto 47831/tcp).${NC}"
        if [ -t 0 ]; then
            read -r -p "¿Querés abrir el puerto 47831/tcp para tu LAN ahora? [S/n] " REPLY
            REPLY="${REPLY:-S}"
            if [[ "$REPLY" =~ ^[SsYy]$ ]]; then
                sudo ufw allow from 192.168.0.0/16 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'
                sudo ufw allow from 10.0.0.0/8 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'
                sudo ufw allow from 172.16.0.0/12 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'
                echo -e "${GREEN}✓ Reglas de UFW aplicadas para OmaDo Mesh.${NC}"
            else
                echo -e "  Podés abrirlo luego ejecutando:"
                echo -e "  sudo ufw allow from 192.168.0.0/16 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'"
                echo -e "  sudo ufw allow from 10.0.0.0/8 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'"
                echo -e "  sudo ufw allow from 172.16.0.0/12 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'"
            fi
        else
            echo -e "  Para sincronizar en LAN (malla P2P OmaDo v3), ejecuta:"
            echo -e "  sudo ufw allow from 192.168.0.0/16 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'"
            echo -e "  sudo ufw allow from 10.0.0.0/8 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'"
            echo -e "  sudo ufw allow from 172.16.0.0/12 to any port 47831 proto tcp comment 'OmaDo Mesh LAN'"
        fi
    fi

    # Configure Hyprland floating window rule if Omarchy/Hyprland config exists
    if [ -f "$HOME/.config/hypr/hyprland.lua" ]; then
        if ! grep -q "OmaDo (Quick Add|Snooze)" "$HOME/.config/hypr/hyprland.lua"; then
            cp -p "$HOME/.config/hypr/hyprland.lua" "$HOME/.config/hypr/hyprland.lua.omado.bak"
            TMP_HYPR=$(mktemp "$HOME/.config/hypr/.hyprland.lua.XXXXXX")
            if grep -q 'title = "OmaDo Quick Add"' "$HOME/.config/hypr/hyprland.lua"; then
                sed 's|title = "OmaDo Quick Add"|title = "^OmaDo (Quick Add|Snooze)$"|g' "$HOME/.config/hypr/hyprland.lua" > "$TMP_HYPR"
            else
                cat "$HOME/.config/hypr/hyprland.lua" > "$TMP_HYPR"
                printf '\n-- OmaDo Quick Add and Snooze floating overlays\no.window({ title = "^OmaDo (Quick Add|Snooze)$" }, { float = true, center = true, pin = true })\n' >> "$TMP_HYPR"
            fi
            mv "$TMP_HYPR" "$HOME/.config/hypr/hyprland.lua"
            if command -v hyprctl &>/dev/null; then
                hyprctl reload &>/dev/null || true
                CONFIG_ERRORS=$(hyprctl configerrors 2>/dev/null || true)
                if [ -n "$CONFIG_ERRORS" ]; then
                    echo -e "${YELLOW}! Hyprland reportó errores tras agregar la regla; restaurando respaldo:${NC}\n$CONFIG_ERRORS"
                    mv "$HOME/.config/hypr/hyprland.lua.omado.bak" "$HOME/.config/hypr/hyprland.lua"
                    hyprctl reload &>/dev/null || true
                else
                    echo -e "${GREEN}✓ Regla de ventana flotante para Hyprland configurada en ~/.config/hypr/hyprland.lua.${NC}"
                fi
            else
                echo -e "${GREEN}✓ Regla de ventana flotante para Hyprland configurada en ~/.config/hypr/hyprland.lua.${NC}"
            fi
        fi
    fi
fi

echo -e "\n${GREEN}✓ ¡OmaDo v${VERSION} se instaló correctamente!${NC}"
echo -e "Podés abrirlo desde el ${BLUE}menú de aplicaciones de Omarchy${NC} o ejecutando '${BLUE}omado${NC}' en la terminal."
