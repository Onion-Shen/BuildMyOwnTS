// bmts 的模块系统由宿主显式注册，不做路径解析与 npm 语义：
// require 只接受模块名字符串，找不到模块或初始化失败都会抛出异常。
declare function require(name: string): any;
