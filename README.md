# putty-tabs

PuTTY 0.85에 탭과 몇 가지 편의 기능을 더한 개인용 Windows 버전입니다.

*A personal, unofficial build of PuTTY 0.85 for Windows, with tabs, file-based sessions, OSC 52 clipboard and auto-login. The documentation is in Korean.*

> PuTTY 공식 배포판이 아닙니다. 원본은 [PuTTY 홈페이지](https://www.chiark.greenend.org.uk/~sgtatham/putty/)에 있습니다. 이 버전의 문제를 PuTTY 개발자에게 알리지 마세요.

![탭 세 개를 바둑판으로 본 화면](images/tabs.png)

## 추가한 기능

- **탭**: 세션 여러 개를 한 창에서 엽니다. 탭을 끌어 순서를 바꾸거나, 접속을 유지한 채 다른 창으로 옮기거나 새 창으로 떼어 낼 수 있습니다. 바둑판으로 한꺼번에 볼 수도 있습니다. 배율이 다른 모니터로 옮기면 글자 크기도 따라 바뀝니다.
- **세션 폴더**: 세션과 호스트 키를 레지스트리 대신 실행 파일 옆의 폴더에 저장합니다. KiTTY의 세션 폴더를 그대로 쓸 수 있습니다.
- **자동 로그인**: 세션에 비밀번호를 암호화(Windows DPAPI)해 저장하고, 첫 비밀번호 질문에 답합니다.
- **OSC 52**: tmux나 vim에서 복사한 내용을 Windows 클립보드로 받습니다.
- **화면**: 기본 글꼴 D2Coding, 스크롤바 너비와 설정 창의 세션 목록 크기 조절.

## 빌드

Visual Studio 2022(C++)와 CMake가 필요합니다.

```bat
git clone https://github.com/pgmjeong/putty-tabs.git
cd putty-tabs
build-local.bat
```

결과물은 저장소 바깥의 `..\dist\putty.exe`에 놓입니다. 실행 파일 하나로 동작하며, Visual C++ 재배포 패키지가 필요 없습니다.

## 시작하기

1. `putty.exe`와 같은 폴더에 `putty.ini`를 만듭니다. ANSI(CP949)나 영문만으로 저장하세요.

   ```ini
   [PuTTY]
   TabSupport=yes
   TabTitleBar=yes
   TabWindowSize=80%x70%
   savemode=dir

   [ConfigBox]
   height=21
   ```

   `savemode=dir`을 넣으면 레지스트리에 저장된 기존 PuTTY 세션은 목록에 나오지 않습니다. 기존 세션을 계속 쓰려면 이 줄을 빼세요.

2. `putty.exe`를 실행해 세션을 저장하고 엽니다.

3. 여러 세션을 한 번에 열려면 bat 파일을 만듭니다. `-tabgroup` 이름이 같으면 한 창에 모입니다.

   ```bat
   start "" "%~dp0putty.exe" -tabgroup work -load "web-server"
   start "" "%~dp0putty.exe" -tabgroup work -load "db-server"
   ```

| 단축키 | 동작 |
|---|---|
| `Ctrl+Tab` | 다음 탭 |
| `Ctrl+Shift+Tab` | 이전 탭 |
| `Ctrl+F4` | 탭 닫기 |

모든 옵션과 고친 파일 목록은 [LOCAL-CHANGES.md](LOCAL-CHANGES.md)에 있습니다.

## 라이선스

PuTTY와 같은 MIT 라이선스입니다. 전문은 [LICENCE](LICENCE)에 있습니다. PuTTY의 저작권은 Simon Tatham과 기여자들에게 있습니다. 원본 소스의 안내문은 [README](README)에 있습니다.
