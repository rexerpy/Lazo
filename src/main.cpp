#include "App.h"

#include <ole2.h>
#include <windows.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    const HRESULT ole = OleInitialize(nullptr);
    if (FAILED(ole)) {
        MessageBoxW(nullptr, L"No se pudo iniciar el soporte del portapapeles", L"Lazo", MB_OK | MB_ICONERROR);
        return 1;
    }
    int result = 1;
    try {
        lazo::App app(instance);
        result = app.run(showCommand);
    } catch (...) {
        MessageBoxW(nullptr, L"Lazo encontró un error inesperado", L"Lazo", MB_OK | MB_ICONERROR);
    }
    OleUninitialize();
    return result;
}
