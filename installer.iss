; Instalador de Servicios de Radio Mail (Inno Setup 6).
; Instala encima de la versión que haya, con icono en el escritorio y actualización silenciosa.
[Setup]
AppName=Servicios de Radio Mail
AppVersion=0.1.3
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
CloseApplications=yes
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
{ Cierra la app si está abierta antes de copiar los archivos. }
{ Sin esto, Inno no puede sobrescribir el .exe en ejecución y la instalación falla. }
function SePuedeEscribir(const FileName: String): Boolean;
var
  F: Integer;
begin
  F := FileOpen(FileName, fmOpenWrite or fmShareExclusive);
  if F <> -1 then
  begin
    FileClose(F);
    Result := True;
  end
  else
    Result := False;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ResultCode: Integer;
  ExePath: String;
  Intento: Integer;
begin
  Result := '';
  NeedsRestart := False;
  ExePath := ExpandConstant('{app}\servicios_radio_correo.exe');
  if not FileExists(ExePath) then Exit;
  for Intento := 1 to 8 do
  begin
    if SePuedeEscribir(ExePath) then Exit;
    Exec(ExpandConstant('{sys}\taskkill.exe'), '/IM servicios_radio_correo.exe /F', '',
         SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Sleep(700);
  end;
  if not SePuedeEscribir(ExePath) then
    Result := 'No se ha podido cerrar Servicios de Radio Mail. Cierra el programa desde el icono de la bandeja del sistema (Ctrl+Alt+F4) y vuelve a ejecutar el instalador.';
end;
