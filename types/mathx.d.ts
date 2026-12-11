// tests/native/mathx_module.cpp 的示例声明。
// require() 的返回类型是 any；本文件用于说明原生模块作者应提供的声明形态。
declare module "mathx" {
  export function gcd(a: number, b: number): number;
  export function clamp(value: number, low: number, high: number): number;
  export const version: string;
}
