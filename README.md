# IA2でアクセシビリティ情報を取得するやつ

1. [LinuxA11y/IAccessible2](https://github.com/LinuxA11y/IAccessible2) から`ia2_api_all.idl`を生成
2. `midl ia2_api_all.idl`を実行
3. `ia2_api_all_i.c`、`ia2_api_all_i.obj`、`ia2_api_all.h`が生成される
4. `cl /utf-8 main.cpp ia2_api_all_i.c oleacc.lib ole32.lib oleaut32.lib user32.lib`を実行
5. `main.exe`が生成されるので実行

詳細は[IA2からアクセシビリティ情報を取得するやつ - mehm8128](https://scrapbox.io/mehm8128/IA2%E3%81%8B%E3%82%89%E3%82%A2%E3%82%AF%E3%82%BB%E3%82%B7%E3%83%93%E3%83%AA%E3%83%86%E3%82%A3%E6%83%85%E5%A0%B1%E3%82%92%E5%8F%96%E5%BE%97%E3%81%99%E3%82%8B%E3%82%84%E3%81%A4)を参考。

`main.cpp`はほとんどGitHub Copilotくんが書いたものに、手動でコメントを足しています。
