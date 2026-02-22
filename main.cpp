#include <windows.h>
#include <oleacc.h>
#include <servprov.h>
#include <stdio.h>
#include <io.h>
#include <fcntl.h>
#include <string>
#include <vector>

#include "ia2_api_all.h"

#pragma comment(lib, "oleacc.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "user32.lib")

// アクセシビリティツリーを再帰で辿るときの最大深さ。
// 無限再帰や極端に深いツリーでの暴走を防ぐための安全策。
const int kMaxDepth = 12;

// VARIANT を「自分自身(CHILDID_SELF)」として初期化する共通処理。
// MSAA/IA2 では「要素そのもの」と「子ID」を同じ API で扱うため、
// この初期化を頻繁に使う。
// ref: https://qiita.com/Tadataka_Takahashi/items/fd4ebeee0bcb35ef2b94
void initChildSelf(VARIANT* v)
{
    VariantInit(v);
    v->vt = VT_I4; // 4 byte signed int
    v->lVal = CHILDID_SELF; // ref: https://learn.microsoft.com/ja-jp/windows/win32/winauto/how-child-ids-are-used-in-parameters
}

// 指定ウィンドウ(HWND)から IAccessible ルートを取得する。
// まず OBJID_CLIENT を試し、失敗したら OBJID_WINDOW を試す。
// 実装によってどちらで取れるかが異なるため、2段階でフォールバックしている。
bool getAccessibleFromWindow(HWND hwnd, IAccessible** outAcc)
{
    if (!outAcc) return false;
    *outAcc = NULL;

    IAccessible* acc = NULL;
    // AccessibleObjectFromWindow: https://learn.microsoft.com/ja-jp/windows/win32/api/oleacc/nf-oleacc-accessibleobjectfromwindow
    // OBJID_CLIENT: https://learn.microsoft.com/ja-jp/windows/win32/winauto/object-identifiers
    // accにルートへのアドレスが入る
    HRESULT hr = AccessibleObjectFromWindow(hwnd, OBJID_CLIENT, IID_IAccessible, (void**)&acc);
    if (SUCCEEDED(hr) && acc)
    {
        *outAcc = acc;
        return true;
    }

    // 取得できない場合はウィンドウ全体を対象に再試行。
    hr = AccessibleObjectFromWindow(hwnd, OBJID_WINDOW, IID_IAccessible, (void**)&acc);
    if (SUCCEEDED(hr) && acc)
    {
        *outAcc = acc;
        return true;
    }

    return false;
}

// IAccessible から IAccessible2 を取得する。
// 直接 QueryInterface できる場合と、IServiceProvider 経由でしか
// 取得できない場合があるので、両方を順に試す。
bool tryGetIA2(IAccessible* acc, IAccessible2** outIA2)
{
    if (!acc || !outIA2) return false;
    *outIA2 = NULL;

    // まずは最短ルート: 直接 QI。
    if (SUCCEEDED(acc->QueryInterface(IID_IAccessible2, (void**)outIA2)) && *outIA2)
    {
        return true;
    }

    // 直接取れない場合は IServiceProvider を取得して QueryService を試す。
    IServiceProvider* sp = NULL;
    if (FAILED(acc->QueryInterface(IID_IServiceProvider, (void**)&sp)) || !sp)
    {
        return false;
    }

    IAccessible2* ia2 = NULL;
    // IID_IAccessible サービス上の IID_IAccessible2 を要求。
    HRESULT hr = sp->QueryService(IID_IAccessible, IID_IAccessible2, (void**)&ia2);
    sp->Release();

    if (SUCCEEDED(hr) && ia2)
    {
        *outIA2 = ia2;
        return true;
    }

    return false;
}

// ロール情報を表示用の文字列に変換する。
// 可能なら IA2 ロール値も付加し、さらに MSAA ロールも併記する。
// 例: "ia2:123 msaa:push button(43)"
std::wstring roleToText(IAccessible* acc, VARIANT child)
{
    std::wstring result;

    // IA2 の role() は「要素自身」に対して意味を持つため、
    // CHILDID_SELF のときだけ取得を試す。
    if (child.vt == VT_I4 && child.lVal == CHILDID_SELF)
    {
        IAccessible2* ia2 = NULL;
        if (tryGetIA2(acc, &ia2))
        {
            long ia2Role = 0;
            if (SUCCEEDED(ia2->role(&ia2Role)) && ia2Role != 0)
            {
                // IA2 側の数値ロールを先頭に入れる。
                result = L"ia2:" + std::to_wstring(ia2Role);
            }
            ia2->Release();
        }
    }

    // MSAA 側の role も取得して併記する。
    // 文字列(BSTR)で返る場合と数値(VT_I4)で返る場合がある。
    VARIANT vRole;
    VariantInit(&vRole);
    if (SUCCEEDED(acc->get_accRole(child, &vRole)))
    {
        if (vRole.vt == VT_BSTR && vRole.bstrVal)
        {
            if (!result.empty()) result += L" ";
            result += L"msaa:";
            result += vRole.bstrVal;
        }
        else if (vRole.vt == VT_I4)
        {
            WCHAR roleBuf[128] = {0};
            // 標準ロール名(例: "push button")を取得。
            // GetRoleTextW: https://learn.microsoft.com/ja-jp/windows/win32/api/oleacc/nf-oleacc-getroletextw
            UINT n = GetRoleTextW((DWORD)vRole.lVal, roleBuf, 127);
            if (!result.empty()) result += L" ";
            result += L"msaa:";
            if (n > 0)
            {
                // 名前 + 生の数値を両方出して、照合しやすくする。
                result += roleBuf;
                result += L"(" + std::to_wstring(vRole.lVal) + L")";
            }
            else
            {
                // ロール名が引けない場合は数値だけ表示。
                result += std::to_wstring(vRole.lVal);
            }
        }
    }
    // VARIANT 内部の動的メモリを解放。
    VariantClear(&vRole);

    if (result.empty())
    {
        // どちらも取得できないケースのフォールバック。
        result = L"unknown";
    }

    return result;
}

// accName を安全に std::wstring 化するヘルパー。
// 取得できない場合は空文字を返す。
std::wstring nameToText(IAccessible* acc, VARIANT child)
{
    // BSTR: https://learn.microsoft.com/ja-jp/previous-versions/windows/desktop/automat/bstr
    BSTR name = NULL;
    std::wstring text;
    if (SUCCEEDED(acc->get_accName(child, &name)) && name)
    {
        text = name;
        // BSTR は呼び出し側で解放が必要。
        SysFreeString(name);
    }
    return text;
}

// ツリー1ノード分を表示する。
// prefix と isLast は「木構造の罫線」を表現するために使う。
void printTreeNode(IAccessible* acc, VARIANT child, const std::wstring& prefix, bool isLast)
{
    std::wstring role = roleToText(acc, child);
    std::wstring name = nameToText(acc, child);

    wprintf(L"%s%s[%s]", prefix.c_str(), isLast ? L"└─" : L"├─", role.c_str());
    if (!name.empty())
    {
        wprintf(L" \"%s\"", name.c_str());
    }
    wprintf(L"\n");
}

// IAccessible ツリーを再帰で辿って表示する本体。
// depth/prefix/isLast で現在位置と描画状態を管理する。
void walkAccessibleTree(IAccessible* acc, int depth, const std::wstring& prefix, bool isLast)
{
    if (!acc) return;

    // まず現在ノード(SELF)を出力。
    VARIANT self;
    initChildSelf(&self);
    printTreeNode(acc, self, prefix, isLast);

    if (depth >= kMaxDepth)
    {
        // 深さ制限到達時はメッセージを出して打ち切る。
        std::wstring childPrefix = prefix + (isLast ? L"  " : L"│ ");
        wprintf(L"%s└─(depth limit)\n", childPrefix.c_str());
        return;
    }

    // 子要素数を取得。0 以下なら葉ノードとして終了。
    long childCount = 0;
    if (FAILED(acc->get_accChildCount(&childCount)) || childCount <= 0)
    {
        return;
    }

    // AccessibleChildren に渡す VARIANT 配列を用意。
    std::vector<VARIANT> children((size_t)childCount);
    for (long i = 0; i < childCount; ++i)
    {
        VariantInit(&children[(size_t)i]);
    }

    long obtained = 0;
    // まとめて子を取得。obtained が実際に取れた数。
    // https://learn.microsoft.com/ja-jp/windows/win32/api/oleacc/nf-oleacc-accessiblechildren
    HRESULT hr = AccessibleChildren(acc, 0, childCount, children.data(), &obtained);
    if (FAILED(hr) || obtained <= 0)
    {
        // 失敗時も確保済み VARIANT を必ず解放。
        for (long i = 0; i < childCount; ++i)
        {
            VariantClear(&children[(size_t)i]);
        }
        return;
    }

    // 次の階層で使う prefix を生成。
    std::wstring nextPrefix = prefix + (isLast ? L"  " : L"│ ");

    for (long i = 0; i < obtained; ++i)
    {
        VARIANT& child = children[(size_t)i];
        bool childIsLast = (i == obtained - 1);

        // VT_DISPATCH: IDispatch *
        // ref: https://learn.microsoft.com/ja-jp/windows/win32/winauto/idispatch-interface
        if (child.vt == VT_DISPATCH && child.pdispVal)
        {
            // 子が IDispatch(=オブジェクト)なら IAccessible を取り直して再帰。
            IAccessible* childAcc = NULL;
            // QueryInterface: https://learn.microsoft.com/ja-jp/windows/win32/api/unknwn/nf-unknwn-iunknown-queryinterface(refiid_void)
            if (SUCCEEDED(child.pdispVal->QueryInterface(IID_IAccessible, (void**)&childAcc)) && childAcc)
            {
                walkAccessibleTree(childAcc, depth + 1, nextPrefix, childIsLast);
                childAcc->Release();
            }
        }
        else if (child.vt == VT_I4)
        {
            // 子が child ID のみの場合は、親 acc と child ID の組で表示。
            printTreeNode(acc, child, nextPrefix, childIsLast);
        }

        // 各 child の後始末。BSTR/IDispatch などを安全に解放。
        VariantClear(&child);
    }
}

int main()
{
    // コンソールを UTF-8 / ワイド文字出力モードに設定。
    // 日本語や罫線文字(└─ など)が崩れにくくなる。
    SetConsoleOutputCP(CP_UTF8);
    _setmode(_fileno(stdout), _O_U8TEXT);

    // COM を現在スレッドで初期化。
    // IAccessible / IA2 の利用に必須。
    HRESULT hr = CoInitialize(NULL);
    if (FAILED(hr))
    {
        wprintf(L"COM初期化に失敗しました: 0x%08X\n", hr);
        return 1;
    }

    // ユーザーが対象ウィンドウを前面にする待ち時間。
    wprintf(L"3秒以内にブラウザの目的ページを前面にしてください...\n");
    Sleep(3000);

    // 前面ウィンドウを取得し、そのアクセシビリティツリーを辿る。
    HWND hwnd = GetForegroundWindow();
    if (!hwnd)
    {
        wprintf(L"前面ウィンドウ取得失敗\n");
        CoUninitialize();
        return 1;
    }

    // ルート IAccessible を取得。
    IAccessible* root = NULL;
    if (!getAccessibleFromWindow(hwnd, &root) || !root)
    {
        wprintf(L"IAccessible取得失敗 (ブラウザを前面にして再実行してください)\n");
        CoUninitialize();
        return 1;
    }

    // 見出しを出してツリー表示開始。
    wprintf(L"\nAccessibility tree\n");
    wprintf(L"------------------\n");
    walkAccessibleTree(root, 0, L"", true);

    // COM オブジェクト/ランタイムの後始末。
    root->Release();
    CoUninitialize();

    // 実行直後にコンソールが閉じないように待機。
    wprintf(L"\nEnterキーで終了...");
    getchar();
    return 0;
}
