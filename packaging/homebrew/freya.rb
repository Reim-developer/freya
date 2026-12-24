class Freya < Formula
  desc "Statically typed programming language with a JIT"
  homepage "https://github.com/Reim-developer/freya"
  version "0.2.0"
  license "Apache-2.0"

  on_macos do
    on_arm do
      url "https://github.com/Reim-developer/freya/releases/download/v#{version}/freya-macos-arm64.tar.gz"
    end
    on_intel do
      url "https://github.com/Reim-developer/freya/releases/download/v#{version}/freya-macos-x86_64.tar.gz"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/Reim-developer/freya/releases/download/v#{version}/freya-linux-arm64.tar.gz"
    end
    on_intel do
      url "https://github.com/Reim-developer/freya/releases/download/v#{version}/freya-linux-x86_64.tar.gz"
    end
  end

  def install
    bin.install "bin/freya"
    bin.install "bin/freya-lsp"
    (share/"freya").install "share/freya/std"
    include.install "include/Freya.h"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/freya --version")
    assert_match "freya-lsp", shell_output("#{bin}/freya-lsp --version")
  end
end
