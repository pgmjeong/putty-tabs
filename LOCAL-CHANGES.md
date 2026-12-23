# 이 저장소에 대하여

PuTTY 0.85 릴리스 소스를 제가 쓰기 편하게 수정한 개인용 버전입니다.
This is PuTTY 0.85 with a few additions for my own convenience.

원본과 다른 곳은 소스에서 `LOCAL` 이라는 주석으로 찾을 수 있습니다.

## 추가한 기능

| 기능 | 설명 | 주로 고친 파일 |
|---|---|---|
| 탭 | 세션 여러 개를 한 창의 탭으로 엽니다. 세션마다 프로세스는 따로이고, 터미널 창만 탭 창 안에 넣습니다. | `windows/tabs.c`, `windows/tabs.h`, `windows/window.c`, `windows/putty.c` |
| OSC 52 | 서버(tmux, vim 등)에서 복사한 내용을 Windows 클립보드로 받습니다. 클립보드를 읽어 가는 요청에는 응답하지 않습니다. | `terminal/terminal.c`, `terminal/terminal.h` |
| putty.ini | 실행 파일과 같은 폴더의 `putty.ini`에서 아래 옵션을 읽습니다. | `windows/extras.c`, `windows/extras.h` |
| 스크롤바 너비 | 스크롤바를 시스템 기본보다 좁게 만듭니다. | `windows/window.c` |
| 자동 로그인 | 세션에 비밀번호를 저장해 두고 첫 비밀번호 질문에 자동으로 답합니다. | `conf.h`, `settings.c`, `cmdline.c`, `config.c` |
| 기본 글꼴 | 글꼴을 따로 저장하지 않은 세션은 D2Coding 10pt로 뜹니다. D2Coding이 설치되어 있지 않으면 원본처럼 Courier New를 씁니다. | `windows/utils/defaults.c` |
| 세션 폴더 | 저장된 세션과 서버 호스트 키를 레지스트리 대신 실행 파일 옆의 폴더에 둡니다. | `windows/filestore.c`, `windows/filestore.h`, `windows/storage.c` |
| 설정 창 크기 | 저장된 세션 목록의 줄 수를 정하고, 설정 창도 그만큼 키웁니다. | `config.c`, `windows/dialog.c`, `windows/extras.c` |
| 크래시 기록 | 프로그램이 죽으면 `crash` 폴더에 보고서와 덤프를 남깁니다. 세션이 비정상으로 끝나 탭이 사라지면 그 이유를 `crash\tabs.log`에 적습니다. 정상 종료는 적지 않습니다. | `windows/extras.c` |

## putty.ini

`putty.exe`와 같은 폴더에 둡니다. 구역 이름은 `[PuTTY]`입니다. KiTTY에서 쓰던 파일도 그대로 쓸 수 있도록 `[KiTTY]`도 읽습니다.
파일은 ANSI(CP949) 또는 영문만으로 저장하세요. UTF-8 BOM이 붙으면 첫 줄을 읽지 못합니다.

```ini
[PuTTY]
TabSupport=cmdline
TabTitleBar=yes
TabTiled=yes
TabIcons=terminal
TabWindowSize=80%x70%
ScrollBarWidth=50%
```

| 키 | 값 | 뜻 |
|---|---|---|
| `TabSupport` | `no`(기본) / `yes` / `single` / `cmdline` | `yes`: 세션을 열 때마다 새 탭 창을 띄웁니다. 그 창의 `+` 버튼으로 연 세션은 같은 창의 탭이 됩니다. 여러 세션을 처음부터 한 창에 모으려면 `-tabgroup`을 씁니다. `single`: 모든 세션을 한 창에 모읍니다. `cmdline`: 바로가기나 bat처럼 명령줄로 세션을 지정했을 때만 탭으로, 설정 창에서 Open 하면 따로 창으로. |
| `TabTitleBar` | `yes` / `no`(기본) | 탭을 창 제목 표시줄에 넣습니다. |
| `TabTiled` | `yes` / `no`(기본) | 시작할 때 모든 탭을 바둑판으로 한꺼번에 보여 줍니다. 메뉴에서 바꿀 수 있습니다. |
| `TabIcons` | `terminal`(기본) / `putty` / `no` | 탭 이름 앞의 아이콘. |
| `TabWindowSize` | `1280x800`, `80%x70%`, `1280x800+40+40`, `max` | 탭 창이 처음 뜰 때의 크기. `%`는 작업 영역 기준. 크기만 쓰면 화면 가운데에 놓습니다. bat 파일 안에서는 `%`를 `%%`로 씁니다. |
| `savemode` | `dir` | 아래 "세션 폴더"를 씁니다. 없으면 원본처럼 레지스트리를 씁니다. |
| `ScrollBarWidth` | `8`(픽셀) 또는 `50%` | 스크롤바 너비. 없거나 0이면 시스템 스크롤바 그대로. |

`[ConfigBox]` 구역의 `height`는 설정 창의 세션 목록에 보일 줄 수입니다(기본 7). 설정 창도 함께 커지며, 화면보다 커지지는 않습니다.

```ini
[ConfigBox]
height=21
```

## 명령줄 옵션

| 옵션 | 뜻 |
|---|---|
| `-tabgroup 이름` | 같은 이름끼리 한 탭 창에 모입니다. 이름이 다르면 창도 따로 생깁니다. |
| `-tabsize 크기` | 이번에 새로 뜨는 탭 창의 크기. `putty.ini`의 `TabWindowSize`보다 우선합니다. |

예:

```bat
start "" "%~dp0putty.exe" -tabgroup work -load "세션A"
start "" "%~dp0putty.exe" -tabgroup work -load "세션B"
```

탭 안에서: `Ctrl+Tab` 다음 탭, `Ctrl+Shift+Tab` 이전 탭, `Ctrl+F4` 탭 닫기. 탭을 마우스로 끌면 끄는 동안 바로 자리가 바뀝니다.

탭을 다른 창으로 옮길 수도 있습니다. 접속은 끊기지 않습니다.

- 다른 PuTTY 창의 탭 줄에 놓으면 그 창의 탭이 됩니다. 들어갈 자리가 색 막대로 표시됩니다.
- 그 밖의 곳에 놓으면 새 창으로 떨어져 나옵니다. 탭이 하나뿐인 창에서는 아무 일도 없습니다.
- 마지막 탭을 다른 창에 넘긴 창은 저절로 닫힙니다.
- 같은 `putty.exe`로 연 창끼리만 됩니다.

## 자동 로그인

설정 창의 **Connection → Data → Auto-login password**에 비밀번호를 넣고 세션을 저장합니다.

- 저장할 때 Windows DPAPI로 암호화합니다. 같은 PC의 같은 Windows 계정에서만 풀립니다. 다른 PC로 세션을 옮기면 비밀번호는 다시 입력해야 합니다.
- 첫 번째 비밀번호 질문에 한 번만 보냅니다. 서버가 거부하면 평소처럼 직접 입력하라고 묻습니다.
- 명령줄에 `-pw`를 주면 그쪽이 우선합니다.
- SSH의 비밀번호 인증에만 동작합니다.

## 세션 폴더

`putty.ini`에 `savemode=dir`이 있으면 `putty.exe`와 같은 폴더 아래를 씁니다. KiTTY의 파일 형식과 같아서 KiTTY에서 쓰던 폴더를 그대로 둘 수 있습니다.

- `Sessions\`: 세션마다 파일 하나. 읽기, 저장, 삭제가 모두 여기서 이루어집니다. 하위 폴더는 읽지 않습니다.
- `SshHostKeys\`: 확인한 서버의 호스트 키.
- 이 모드에서는 레지스트리에 저장된 세션과 호스트 키를 보지 않습니다.
- 세션을 저장해도 KiTTY만 쓰는 항목은 파일에 남겨 둡니다. KiTTY의 `Password`는 암호화 방식이 달라 읽지 않으며, 자동 로그인 비밀번호는 `AutoLoginPassword`에 따로 저장합니다.
- SSH 인증 기관(CA) 설정, 최근 세션 목록, 난수 파일은 원본과 같은 곳에 있습니다.

## OSC 52

기본으로 켜져 있습니다. 끄려면 설정 창의 **Terminal → Features → Disable remote-controlled clipboard writing (OSC 52)**를 체크합니다.

tmux에서는 `set -g set-clipboard on`이 필요합니다.

## 빌드

Visual Studio 2022와 CMake가 있으면 `build-local.bat`을 실행합니다. 결과물은 저장소 바깥의 `..\dist\putty.exe`에 놓입니다. C 런타임을 실행 파일에 넣으므로 Visual C++ 재배포 패키지가 없는 PC에서도 실행됩니다.

MinGW로도 빌드됩니다.

```
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static <이 폴더>
cmake --build . --target putty
```

## 새 PuTTY 릴리스로 옮길 때

`windows/tabs.c`, `windows/tabs.h`, `windows/extras.c`, `windows/extras.h`, `windows/filestore.c`, `windows/filestore.h`는 통째로 가져가고, 나머지는 `LOCAL` 주석이 붙은 곳만 다시 넣으면 됩니다(`git diff <원본 커밋>`으로 전부 볼 수 있습니다).
