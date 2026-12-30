; Instalador de Servicios de Radio Mail (Inno Setup 6).
; Instala encima de la versión que haya, con icono en el escritorio y actualización silenciosa.
[Setup]
AppName=Servicios de Radio Mail
AppVersion=0.1.5
LicenseFile=LICENCIA.txt
AppPublisher=Servicios de Radio
AppPublisherURL=https://serviciosderadio.com
DefaultDirName={autopf}\Servicios de Radio Mail
DefaultGroupName=Servicios de Radio Mail
OutputDir=installer-output
OutputBaseFilename=ServiciosRadioMail_Setup_DEV
Compression=lzma2
WizardStyle=modern
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayName=Servicios de Radio Mail
DisableProgramGroupPage=yes
CloseApplications=no
RestartApplications=no
SetupIconFile=

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"

[Tasks]
Name: "desktopicon"; Description: "Crear un icono en el &escritorio"; GroupDescription: "Iconos:"

[Files]
Source: "build\Release\servicios_radio_correo.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "dlls\*.dll"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Servicios de Radio Mail"; Filename: "{app}\servicios_radio_correo.exe"
Name: "{group}\Desinstalar Servicios de Radio Mail"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Servicios de Radio Mail"; Filename: "{app}\servicios_radio_correo.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\servicios_radio_correo.exe"; Flags: nowait

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/IM servicios_radio_correo.exe /F"; Flags: runhidden; RunOnceId: "CerrarAppAntesDeDesinstalar"

[Code]
{ La app se cierra desde el propio instalador, sin pedir nada al usuario.
  Se comprueba de dos formas: el mutex de la app (versiones nuevas) y, sobre todo,
  si el .exe instalado se puede borrar (si esta en ejecucion, Windows lo impide). }

function AppCerrada(): Boolean;
var
  ExePath: String;
begin
  ExePath := ExpandConstant('{app}\servicios_radio_correo.exe');
  if not FileExists(ExePath) then
  begin
    Result := True;
    Exit;
  end;
  { Si el archivo se puede borrar, nadie lo tiene abierto: la app esta cerrada.
    El instalador lo vuelve a copiar despues. }
  Result := DeleteFile(ExePath);
end;

function MatarApp(): Boolean;
var
  ResultCode: Integer;
  Intento: Integer;
begin
  Result := False;
  for Intento := 1 to 12 do
  begin
    if AppCerrada() and (not CheckForMutexes('ServiciosRadioMailMutex')) then
    begin
      Result := True;
      Exit;
    end;
    Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /T /IM servicios_radio_correo.exe', '',
         SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Sleep(500);
  end;
  Result := AppCerrada() and (not CheckForMutexes('ServiciosRadioMailMutex'));
end;

{ Se intenta cerrar antes de enseñar el asistente y otra vez justo antes de copiar. }
function InitializeSetup(): Boolean;
begin
  MatarApp();
  Result := True;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  NeedsRestart := False;
  if MatarApp() then
    Result := ''
  else
    Result := 'No se ha podido cerrar Servicios de Radio Mail. Cierra el programa (Ctrl+Alt+F4 o el icono de la bandeja) y vuelve a ejecutar el instalador.';
end;
