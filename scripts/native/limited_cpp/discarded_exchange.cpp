// Clang 19 supplement for Pal's strict build. std::exchange is an extraction
// primitive. Dropping its result disguises an ordinary object assignment.
#include <clang/AST/ExprCXX.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <llvm/Support/Path.h>
#include <string>
#include <vector>

namespace {
using namespace clang;
class DiscardedExchange final : public ASTConsumer, public RecursiveASTVisitor<DiscardedExchange> {
  using Visitor = RecursiveASTVisitor<DiscardedExchange>;
  SourceManager& sources;
  DiagnosticsEngine& diagnostics;
  std::vector<std::string> roots;
  llvm::DenseMap<FileID, bool> included;
  llvm::DenseSet<unsigned> reported;
  bool owned(SourceLocation location) {
    if(location.isInvalid()) return false;
    location = sources.getExpansionLoc(location);
    auto [it, fresh] = included.try_emplace(sources.getFileID(location), false);
    if(fresh) {
      llvm::SmallString<256> name(sources.getFilename(location));
      llvm::sys::path::remove_dots(name, true);
      for(auto const& root : roots)
        if(name.starts_with(root)) it->second = true;
    }
    return it->second;
  }
  // A dependent std::exchange in a template can be unresolved before instantiation.
  static bool exchange(const CallExpr* call) {
    if(auto* f = call->getDirectCallee()) return f->getIdentifier() && f->getName() == "exchange" && f->isInStdNamespace();
    if(auto* lookup = llvm::dyn_cast<UnresolvedLookupExpr>(call->getCallee()->IgnoreParenImpCasts())) {
      for(auto* decl : lookup->decls()) {
        auto* target = decl->getUnderlyingDecl();
        if(target->getIdentifier() && target->getName() == "exchange" && target->isInStdNamespace()) return true;
      }
    }
    return false;
  }
  void discard(Stmt* statement) {
    auto* value = llvm::dyn_cast_or_null<Expr>(statement);
    if(!value) return;
    value = value->IgnoreUnlessSpelledInSource()->IgnoreParenImpCasts();
    if(auto* cast = llvm::dyn_cast<ExplicitCastExpr>(value); cast && cast->getType()->isVoidType()) return discard(cast->getSubExpr());
    if(auto* cond = llvm::dyn_cast<ConditionalOperator>(value)) {
      discard(cond->getTrueExpr());
      discard(cond->getFalseExpr());
      return;
    }
    if(auto* op = llvm::dyn_cast<BinaryOperator>(value); op && op->getOpcode() == BO_Comma) return discard(op->getRHS());
    auto* call = llvm::dyn_cast<CallExpr>(value);
    if(!call || !exchange(call)) return;
    auto location = call->getExprLoc();
    if(owned(location) && reported.insert(location.getRawEncoding()).second) {
      unsigned code = diagnostics.getCustomDiagID(
          DiagnosticsEngine::Error, "[PAL001] std::exchange discards the previous value; construct the new value or use an explicit state operation");
      diagnostics.Report(location, code);
    }
  }

public:
  DiscardedExchange(CompilerInstance& compiler, std::vector<std::string> paths)
      : sources(compiler.getSourceManager()), diagnostics(compiler.getDiagnostics()), roots(std::move(paths)) {}
  bool TraverseDecl(Decl* decl) {
    if(decl && !llvm::isa<TranslationUnitDecl>(decl) && decl->getLocation().isValid() && !owned(decl->getLocation())) return true;
    return Visitor::TraverseDecl(decl);
  }
  bool VisitStmt(Stmt* stmt) {
    if(auto* body = llvm::dyn_cast<CompoundStmt>(stmt)) {
      for(auto* item : body->body()) discard(item);
    } else if(auto* branch = llvm::dyn_cast<IfStmt>(stmt)) {
      discard(branch->getThen());
      discard(branch->getElse());
      discard(branch->getInit());
    } else if(auto* loop = llvm::dyn_cast<ForStmt>(stmt)) {
      discard(loop->getBody());
      discard(loop->getInit());
      discard(loop->getInc());
    } else if(auto* loop = llvm::dyn_cast<CXXForRangeStmt>(stmt)) {
      discard(loop->getBody());
      discard(loop->getInit());
    } else if(auto* loop = llvm::dyn_cast<WhileStmt>(stmt)) discard(loop->getBody());
    else if(auto* loop = llvm::dyn_cast<DoStmt>(stmt)) discard(loop->getBody());
    else if(auto* label = llvm::dyn_cast<SwitchCase>(stmt)) discard(label->getSubStmt());
    else if(auto* label = llvm::dyn_cast<LabelStmt>(stmt)) discard(label->getSubStmt());
    else if(auto* sw = llvm::dyn_cast<SwitchStmt>(stmt)) discard(sw->getInit());
    else if(auto* op = llvm::dyn_cast<BinaryOperator>(stmt); op && op->getOpcode() == BO_Comma) discard(op->getLHS());
    return true;
  }
  void HandleTranslationUnit(ASTContext& ctx) override { TraverseDecl(ctx.getTranslationUnitDecl()); }
};
class Check final : public PluginASTAction {
  std::vector<std::string> roots;
  bool ParseArgs(const CompilerInstance&, const std::vector<std::string>& args) override {
    for(auto const& arg : args) {
      if(arg.size() <= 5 || !arg.starts_with("root=")) return false;
      roots.push_back(arg.substr(5) + "/");
    }
    return !roots.empty();
  }
  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance& compiler, llvm::StringRef) override {
    return std::make_unique<DiscardedExchange>(compiler, std::move(roots));
  }
};
FrontendPluginRegistry::Add<Check> check("pal_exchange", "reject unused std::exchange results in Pal code");
}
