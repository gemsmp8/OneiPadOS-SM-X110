package org.oneipados.diagnostics

object NativeDiag {
    init { System.loadLibrary("oneios_diag") }
    external fun collect(): String
    external fun vulkanTests(): String
}
