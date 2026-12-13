import pathlib
import sys

path = pathlib.Path(__file__).with_name("route_search_new.cpp")
text = path.read_text(encoding="utf-8")
replacements = [
    ("OutputNode(OwningNode(Inputs.Edge.OutputPin))", "OutputNode(PinOwnerNode(Inputs.Edge.OutputPin))"),
    ("InputNode(OwningNode(Inputs.Edge.InputPin))", "InputNode(PinOwnerNode(Inputs.Edge.InputPin))"),
    (") const\n{\n\treturn {\n\t\tEdge.OutputAnchor,\n\t\tFVector2D(Frame.OutputX",
     ") const\n{\n\treturn TArray<FVector2D>{\n\t\tEdge.OutputAnchor,\n\t\tFVector2D(Frame.OutputX"),
    ("\tif (Candidate.Points.Num() - 2 > Settings.MaxKnotsPerWire)\n",
     "\tif (ExceedsKnotLimit(Candidate))\n"),
    ("\t[[nodiscard]]\n\tbool HasRoutableShape(TConstArrayView<FVector2D> Points) const;\n",
     "\t[[nodiscard]]\n\tbool HasRoutableShape(TConstArrayView<FVector2D> Points) const;\n"
     "\t[[nodiscard]]\n\tbool ExceedsKnotLimit(const FRouteCandidate& Candidate) const;\n"),
    ("bool FRouteSearch::HasRoutableShape(",
     "bool FRouteSearch::ExceedsKnotLimit(const FRouteCandidate& Candidate) const\n"
     "{ return Candidate.Points.Num() - 2 > Settings.MaxKnotsPerWire; }\n\n"
     "bool FRouteSearch::HasRoutableShape("),
]
for old, new in replacements:
    count = text.count(old)
    if count != 1:
        sys.exit(f"expected one match, found {count}: {old[:60]!r}")
    text = text.replace(old, new)
path.write_text(text, encoding="utf-8", newline="\n")
print("patched")
