class Manwise < Formula
  desc "Check command options and read installed manuals through MCP"
  homepage "https://github.com/ArcX-Research/manwise"
  license "MIT"
  head "https://github.com/ArcX-Research/manwise.git", branch: "frontier"

  def install
    system "make", "install", "CC=#{ENV.cc}", "PREFIX=#{prefix}"
  end

  test do
    assert_path_exists man1/"manwise.1"
    result = shell_output(%(#{bin}/manwise call read_manual '{"topic":"manwise","limit":20}' --manpath #{man}))
    assert_equal "ok", JSON.parse(result).fetch("status")
    assert_match "MANWISE", JSON.parse(result).fetch("text").upcase
  end
end
