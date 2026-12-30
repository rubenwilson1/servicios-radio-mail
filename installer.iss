; Instalador de Servicios de Radio Mail (Inno Setup 6).
; Instala encima de la versión que haya, con icono en el escritorio y actualización silenciosa.
[Setup]
AppName=Servicios de Radio Mail
AppVersion=0.1.0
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
Source: "C:\wx\lib\vc14x_x64_dll\*.dll"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Servicios de Radio Mail"; Filename: "{app}\servicios_radio_correo.exe"
Name: "{group}\Desinstalar Servicios de Radio Mail"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Servicios de Radio Mail"; Filename: "{app}\servicios_radio_correo.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\servicios_radio_correo.exe"; Flags: nowait
