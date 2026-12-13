import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
STAGING = pathlib.Path(__file__).parent
TARGET = ROOT / "Source/GraphFormatter/Private/Scorecard/GraphFormatterScorecard.cpp"
BACKUP = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/GraphFormatterScorecard_before_run_split.cpp")

SCOPE_START = "[[nodiscard]]\nbool BuildScope(UEdGraph& Graph, TSet<UEdGraphNode*>& OutScope)\n"
SCOPE_END = "TAutoConsoleVariable<int32> CVarScorecardRemoveUserReroutes(\n"
SCOPE_NEW = """[[nodiscard]]
TOptional<TSet<UEdGraphNode*>> FormatScopeOf(UEdGraph& Graph)
{
\tif (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return {}; }
\tTSet<UEdGraphNode*> Scope;
\tint32 RealNodes = 0;
\tfor (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
\t{
\t\tUEdGraphNode* Node = Pointer.Get();
\t\tif (Node == nullptr) { continue; }
\t\tif (!Node->IsA<UEdGraphNode_Comment>() && !Node->IsA<UK2Node>()) { return {}; }
\t\tScope.Add(Node);
\t\tRealNodes += Node->IsA<UK2Node>() ? 1 : 0;
\t}
\tif (RealNodes < 2) { return {}; }
\treturn Scope;
}
"""
RUN_START = "void RunScorecard(const TArray<FString>& Arguments)\n{\n"
RUN_END = "// WORKAROUND: -ExecCmds runs before Graph.Panel.GridRulePeriod"


def staged(name):
    return (STAGING / name).read_text(encoding="utf-8").replace("\r\n", "\n").strip("\n") + "\n"


def replace_range(text, start_marker, end_marker, new_code, required):
    if text.count(start_marker) != 1:
        sys.exit(f"start marker count {text.count(start_marker)}: {start_marker[:60]!r}")
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    old_body = text[start:end]
    if required not in old_body:
        sys.exit(f"unexpected body at {start_marker[:60]!r}")
    print(f"{start_marker.splitlines()[-1][:70]}: removed {old_body.count(chr(10))}, added {new_code.count(chr(10))}")
    return text[:start] + new_code + "\n" + text[end:]


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    if "FormatScopeOf" in raw:
        sys.exit("already spliced")
    shutil.copy2(TARGET, BACKUP)
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")
    text = replace_range(text, SCOPE_START, SCOPE_END, SCOPE_NEW, "RealNodes")
    text = replace_range(text, RUN_START, RUN_END, staged("scorecard_run_new.cpp"), "bCandidateDiffers")
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print("spliced")


main()
