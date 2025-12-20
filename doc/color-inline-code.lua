local function rgb_to_fraction(r, g, b)
  return string.format("%.3f,%.3f,%.3f", r/255, g/255, b/255)
end

local myblue = rgb_to_fraction(0, 51, 102)

local function escape_latex(str)
  str = str:gsub("\\", "\\textbackslash{}")
  str = str:gsub("([#%%&$_{}])", "\\%1")
  str = str:gsub("%^", "\\textasciicircum{}")
  str = str:gsub("~", "\\textasciitilde{}")
  return str
end

-- Inline code coloring
function Code(elem)
  local safe_text = escape_latex(elem.text)
  return pandoc.RawInline("latex",
    "\\textcolor[rgb]{"..myblue.."}{\\texttt{"..safe_text.."}}")
end

-- Fenced code blocks in tcolorbox with line wrapping
function CodeBlock(elem)
  local safe_text = elem.text:gsub("\\", "\\textbackslash{}")
  return pandoc.RawBlock("latex",
    "\\begin{mycode}\n"
    .. "\\begin{Verbatim}[commandchars=\\\\\\{\\}, breaklines=true, breakanywhere=true]\n"
    .. safe_text
    .. "\n\\end{Verbatim}\n"
    .. "\\end{mycode}")
end
