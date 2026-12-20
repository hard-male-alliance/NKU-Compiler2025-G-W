# Explicit sources make adding an optimization an intentional build change.
add_library(sysy_middleend OBJECT
    module/ir_block.cpp
    module/ir_function.cpp
    module/ir_instruction.cpp
    module/ir_module.cpp
    module/ir_operand.cpp
    pass/analysis/analysis_manager.cpp
    pass/analysis/control_flow_graph.cpp
    pass/analysis/dominance_information.cpp
    pass/analysis/memory_effects.cpp
    pass/analysis/natural_loop.cpp
    pass/common_subexpression_elimination.cpp
    pass/induction_variable_strength_reduction.cpp
    pass/instruction_operands.cpp
    pass/loop_invariant_code_motion.cpp
    pass/memory_to_register.cpp
    pass/optimize.cpp
    pass/remove_unreachable_code.cpp
    pass/remove_unused_definitions.cpp
    visitor/codegen/ast_codegen.cpp
    visitor/codegen/decl_codegen.cpp
    visitor/codegen/expr_codegen.cpp
    visitor/codegen/stmt_codegen.cpp
    visitor/codegen/tensor_codegen.cpp
    visitor/codegen/type_convert.cpp
    visitor/printer/inst_printer.cpp
    visitor/printer/module_printer.cpp
    visitor/utils/rename_visitor.cpp
)
target_link_libraries(sysy_middleend PRIVATE sysy_options)
