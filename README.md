# xfce4-ddc

Plugin para o painel do XFCE 4.20 que ajusta o brilho do monitor via I2C usando `ddcutil`.

## Recursos

- Barra deslizante horizontal para alterar o brilho rapidamente.
- Leitura automática do brilho atual (`getvcp 10`) ao iniciar.
- Escrita com *debounce* para reduzir chamadas repetidas ao mover o slider.

## Dependências

- `gtk+-3.0`
- `libxfce4panel-2.0`
- `libxfce4ui-2`
- `ddcutil`
- `meson` e `ninja`
- `ccache` (opcional para acelerar builds)

## Dependências (Ubuntu/Debian)

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake meson ninja-build ccache \
  libxfce4panel-2.0-dev libxfce4ui-2-dev libgtk-3-dev pkg-config ddcutil
```

## Compilar

```bash
meson setup build --prefix=/usr
meson compile -C build
```

## Instalar

```bash
sudo meson install -C build
```

A biblioteca do plugin é instalada em:

`$libdir/xfce4/panel/plugins/libxfce4-dheddc.so`

E também registra a entrada no menu de plugins em:

`$datadir/xfce4/panel/plugins/xfce4-dheddc.desktop`

## Observações

- O `ddcutil` precisa ter permissão para acessar os dispositivos I2C.
- Em alguns sistemas é necessário adicionar o usuário ao grupo `i2c` e/ou configurar regras `udev`.


## Registro no painel

O arquivo `xfce4-dheddc.desktop` usa o cabeçalho `[Xfce Panel]`, que é o formato esperado pelo XFCE para listar plugins no diálogo **Adicionar novos itens**.
