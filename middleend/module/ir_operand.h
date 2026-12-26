#ifndef __MIDDLEEND_MODULE_IR_OPERAND_H__
#define __MIDDLEEND_MODULE_IR_OPERAND_H__

#include <middleend/ir_defs.h>
#include <transfer.h>
#include <debug.h>
#include <string>
#include <sstream>
#include <map>

namespace ME
{
    class OperandFactory;

    // 一条指令说明“做什么”，操作数（operand）表示指令里提到的一个值、地址或标签。
    // 编译器里的 Operand* 是指向这份描述的 C++ 指针。比如 getImmeI32Operand(4) 返回的
    // 指针指向“常数 4”的描述；生成的程序用的是数 4。它和 IR 里表示程序地址的 ptr 分属两层。
    //
    // 对着 .ll 认名字：%reg_3 → RegOperand，4 → ImmeI32Operand，%Block3 → LabelOperand。
    // 寄存器号和块号都可以是 3，要先看 getType()。只有 REG 才能调用 getRegNum() 取编号。
    class Operand
    {
      private:
        OperandType type;

      protected:
        Operand(OperandType type) : type(type) {}
        virtual ~Operand() = default;

      public:
        OperandType         getType() const { return type; }
        virtual std::string toString() const  = 0;
        virtual size_t      getRegNum() const = 0;
    };

    class RegOperand : public Operand
    {
        friend class OperandFactory;

      public:
        size_t regNum;

      private:
        RegOperand(size_t id) : Operand(OperandType::REG), regNum(id) {}
        virtual ~RegOperand() = default;

      public:
        virtual std::string toString() const override { return "%reg_" + std::to_string(regNum); }
        virtual size_t      getRegNum() const override { return regNum; }
    };

    class ImmeI32Operand : public Operand
    {
        friend class OperandFactory;

      public:
        int value;

      private:
        ImmeI32Operand(int v) : Operand(OperandType::IMMEI32), value(v) {}
        virtual ~ImmeI32Operand() = default;

      public:
        virtual std::string toString() const override { return std::to_string(value); }
        virtual size_t      getRegNum() const override { ERROR("ImmeI32Operand does not have a register"); }
    };

    class ImmeF32Operand : public Operand
    {
        friend class OperandFactory;

      public:
        float value;

      private:
        ImmeF32Operand(float v) : Operand(OperandType::IMMEF32), value(v) {}
        virtual ~ImmeF32Operand() = default;

      public:
        virtual std::string toString() const override
        {
            std::stringstream ss;
            ss << "0x" << std::hex << FLOAT_TO_DOUBLE_BITS(value);
            return ss.str();
        }
        virtual size_t getRegNum() const override { ERROR("ImmeF32Operand does not have a register"); }
    };

    class GlobalOperand : public Operand
    {
        friend class OperandFactory;

      public:
        std::string name;

      private:
        GlobalOperand(const std::string n) : Operand(OperandType::GLOBAL), name(n) {}
        virtual ~GlobalOperand() = default;

      public:
        virtual std::string toString() const override { return "@" + name; }
        virtual size_t      getRegNum() const override { ERROR("GlobalOperand does not have a register"); }
    };

    class LabelOperand : public Operand
    {
        friend class OperandFactory;

      public:
        size_t lnum;

      private:
        LabelOperand(size_t num) : Operand(OperandType::LABEL), lnum(num) {}
        virtual ~LabelOperand() = default;

      public:
        virtual std::string toString() const override { return "%Block" + std::to_string(lnum); }
        virtual size_t      getRegNum() const override { ERROR("LabelOperand does not have a register"); }
    };

    // 操作数工厂（operand factory）让同类、同编号或同字面值的请求共享对象：
    // 两次 getRegOperand(3) 得到同一指针。因此同一个函数内可以用 Operand* 作查找表的键。
    // 跨函数也会取到这个指针，但 straight 的 %reg_3 和 choose 的 %reg_3 各有自己的定义！
    // 这就是替换表、使用次数表等要按函数建立的原因。工厂保管操作数，块只保管指令；
    // 划掉一条 load 后，替换表仍能拿它的结果名去更新其他指令。实现见 ir_operand.cpp。
    class OperandFactory
    {
      private:
        std::map<int, ImmeI32Operand*>        ImmeI32OperandMap;
        std::map<int, ImmeF32Operand*>        ImmeF32OperandMap;
        std::map<size_t, RegOperand*>         RegOperandMap;
        std::map<size_t, LabelOperand*>       LabelOperandMap;
        std::map<std::string, GlobalOperand*> GlobalOperandMap;

        OperandFactory() = default;
        ~OperandFactory();

      public:
        RegOperand*     getRegOperand(size_t id);
        ImmeI32Operand* getImmeI32Operand(int value);
        ImmeF32Operand* getImmeF32Operand(float value);
        GlobalOperand*  getGlobalOperand(const std::string& name);
        LabelOperand*   getLabelOperand(size_t num);

        static OperandFactory& getInstance()
        {
            static OperandFactory instance;
            return instance;
        }
    };
}  // namespace ME

ME::RegOperand*     getRegOperand(size_t id);
ME::ImmeI32Operand* getImmeI32Operand(int value);
ME::ImmeF32Operand* getImmeF32Operand(float value);
ME::GlobalOperand*  getGlobalOperand(const std::string& name);
ME::LabelOperand*   getLabelOperand(size_t num);

std::ostream& operator<<(std::ostream& os, const ME::Operand* op);

#endif  // __MIDDLEEND_MODULE_IR_OPERAND_H__
