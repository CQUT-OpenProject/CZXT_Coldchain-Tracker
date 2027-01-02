%% Copyright 2026 CQUT-OpenProject
%%
%% This work may be distributed and/or modified under the
%% conditions of the LaTeX Project Public License, version 1.3c.
%%
%% CQUT Operating System Course Design Report Template
%% Typography aligned with CQUT undergraduate thesis specification;
%% document structure preserved from the official course design docx template.
%%
\NeedsTeXFormat{LaTeX2e}
\ProvidesClass{cqutoscourse}[2027/01/02 v1.0 CQUT OS course design report template]

% Class options
% Use `hints` (default) / `clean` instead of `draft` / `final` so global LaTeX
% draft mode is NOT accidentally triggered on graphicx or hyperref.
\newif\ifcqutdraft
\cqutdrafttrue
\DeclareOption{hints}{\cqutdrafttrue}
\DeclareOption{clean}{\cqutdraftfalse}
\DeclareOption{draft}{\cqutdrafttrue}
\DeclareOption{final}{\cqutdraftfalse}
\DeclareOption{strict}{\PassOptionsToPackage{strict}{cqutreportfonts}}
\DeclareOption{fandol}{\PassOptionsToPackage{fandol}{cqutreportfonts}}
\DeclareOption{school}{\PassOptionsToPackage{school}{cqutreportfonts}}
\DeclareOption*{\PassOptionsToClass{\CurrentOption}{ctexbook}}
\ProcessOptions\relax

% Prevent `draft` (if passed by user) from disabling graphics/hyperlinks
\PassOptionsToPackage{final}{graphicx}
\PassOptionsToPackage{final}{hyperref}

\PassOptionsToPackage{no-math}{fontspec}
\LoadClass[a4paper,UTF8,zihao=-4,fontset=none,openany,oneside]{ctexbook}

% Page geometry (CQUT thesis specification §7)
\RequirePackage[
  a4paper,
  left=25mm,
  right=20mm,
  top=25mm,
  bottom=25mm,
  headheight=7mm,
  headsep=13mm,
  footskip=15mm
]{geometry}

% Typography & fonts (ctexbook loads xeCJK internally; do not reload xeCJK)
\RequirePackage[nobody]{cqutreportfonts}
\cqutApplyThesisFonts

% Core layout & graphics packages
\RequirePackage{xcolor}
\RequirePackage{graphicx}
\RequirePackage{fancyhdr}
\RequirePackage{titletoc}
\RequirePackage{setspace}
\RequirePackage{amsmath}
\RequirePackage{amssymb}
\RequirePackage{mathspec}
\RequirePackage{booktabs}
\RequirePackage{tabularray}
\UseTblrLibrary{booktabs,amsmath}
\RequirePackage{caption}
\RequirePackage{chngcntr}
\RequirePackage{enumitem}
\RequirePackage{array}
\RequirePackage{multirow}
\RequirePackage{longtable}
\RequirePackage[skins,breakable,listings]{tcolorbox}
\RequirePackage[sort&compress]{gbt7714}
\RequirePackage{hyperref}

% Match Times New Roman for math digits/Latin characters
\IfFontExistsTF{Times New Roman}{%
  \setmathsfont(Digits,Latin){Times New Roman}%
}{}

% Palette
\definecolor{cqut@hintgray}{HTML}{666666}
\definecolor{cqut@headgray}{HTML}{F2F2F2}
\definecolor{cqut@kvgray}{HTML}{F7F7F7}
\definecolor{cqut@border}{HTML}{999999}
\definecolor{cqut@codebg}{HTML}{F5F6F8}
\definecolor{cqut@codeframe}{HTML}{CCCCCC}
\definecolor{cqut@codetitle}{HTML}{E8EAEE}
\definecolor{cqut@placeholderbg}{HTML}{FAFAFA}
\definecolor{cqut@comment}{HTML}{5C6370}
\definecolor{cqut@keyword}{HTML}{0B4F6C}
\definecolor{cqut@string}{HTML}{2E6F40}

% Base paragraph & spacing settings (CQUT thesis specification §6, §7)
\setlength{\parindent}{2em}
\setlength{\parskip}{0pt}
\setstretch{1.5}
\emergencystretch=2em
\setcounter{secnumdepth}{3}
\setcounter{tocdepth}{3}

% Hyperref setup
\hypersetup{
  hidelinks,
  unicode=true,
  hypertexnames=false
}

% Metadata macros
\makeatletter
\def\cqut@university{重庆理工大学}
\def\cqut@coursename{操作系统课程设计}
\def\cqut@reportkind{报告}
\def\cqut@title{题目名称}
\def\cqut@college{计算机科学与工程学院}
\def\cqut@major{物联网工程}
\def\cqut@memberone{学号\quad 姓名}
\def\cqut@membertwo{}
\def\cqut@memberthree{}
\def\cqut@memberfour{}
\def\cqut@memberfive{}
\def\cqut@advisor{物联网工程专业教师}
\def\cqut@date{2026.12.17\textasciitilde 2027.1.6}

\newcommand{\university}[1]{\def\cqut@university{#1}}
\newcommand{\coursename}[1]{\def\cqut@coursename{#1}}
\newcommand{\reportkind}[1]{\def\cqut@reportkind{#1}}
\newcommand{\reporttitle}[1]{\def\cqut@title{#1}}
\newcommand{\college}[1]{\def\cqut@college{#1}}
\newcommand{\major}[1]{\def\cqut@major{#1}}
\newcommand{\memberone}[1]{\def\cqut@memberone{#1}}
\newcommand{\membertwo}[1]{\def\cqut@membertwo{#1}}
\newcommand{\memberthree}[1]{\def\cqut@memberthree{#1}}
\newcommand{\memberfour}[1]{\def\cqut@memberfour{#1}}
\newcommand{\memberfive}[1]{\def\cqut@memberfive{#1}}
\newcommand{\advisor}[1]{\def\cqut@advisor{#1}}
\newcommand{\reportdate}[1]{\def\cqut@date{#1}}

% Cover page (preserves docx layout with CQUT horizontal logo asset)
\newcommand{\cqut@coverrow}[2]{%
  \makebox[6.2em][s]{\cqutsongti\zihao{-3}#1} &
  \makebox[0pt][l]{\rule[-0.35em]{21em}{0.6pt}}\makebox[21em][c]{\cqutfangsong\zihao{-3}#2} \\[0.9em]%
}
\newcommand{\cqut@coverrowplain}[2]{%
  \makebox[6.2em][l]{\cqutsongti\zihao{-3}#1} &
  \makebox[0pt][l]{\rule[-0.35em]{21em}{0.6pt}}\makebox[21em][c]{\cqutfangsong\zihao{-3}#2} \\[0.9em]%
}
\newcommand{\cqut@coverrowopt}[2]{%
  \ifx\relax#2\relax\else
    \makebox[6.2em][l]{\cqutsongti\zihao{-3}#1} &
    \makebox[0pt][l]{\rule[-0.35em]{21em}{0.6pt}}\makebox[21em][c]{\cqutfangsong\zihao{-3}#2} \\[0.9em]%
  \fi
}
\newcommand{\makecover}{%
  \clearpage
  \thispagestyle{empty}
  \begingroup
  \setlength{\parindent}{0pt}
  \setstretch{1.2}
  \vspace*{0.8cm}
  \begin{center}
    \cqutCoverLogoHorizontal[11.2cm]
  \end{center}
  \vspace{1.8cm}
  \begin{center}
    {\cqutheiti\fontsize{36bp}{44bp}\selectfont \cqut@coursename\par}
    \vspace{0.2cm}
    {\cqutheiti\fontsize{36bp}{44bp}\selectfont \cqut@reportkind\par}
  \end{center}
  \vspace{1.4cm}
  \begin{center}
    {\cqutsongti\zihao{2}题目：}%
    \parbox[b]{11.0cm}{%
      \centering\cqutheiti\zihao{2}\cqut@title\par
      \vspace{0.18em}\hrule height 0.8pt
    }
  \end{center}
  \vspace{1.5cm}
  \begin{center}
    \begin{tabular}{@{}l@{\hspace{0.8em}}l@{}}
      \cqut@coverrow{学\hfill 院}{\cqut@college}
      \cqut@coverrow{专\hfill 业}{\cqut@major}
      \cqut@coverrowplain{小组成员 1}{\cqut@memberone}
      \cqut@coverrowopt{小组成员 2}{\cqut@membertwo}
      \cqut@coverrowopt{小组成员 3}{\cqut@memberthree}
      \cqut@coverrowopt{小组成员 4}{\cqut@memberfour}
      \cqut@coverrowopt{小组成员 5}{\cqut@memberfive}
      \cqut@coverrow{指\hfill 导\hfill 教\hfill 师}{\cqut@advisor}
      \cqut@coverrow{时\hfill 间}{\cqut@date}
    \end{tabular}
  \end{center}
  \vfill
  \endgroup
  \clearpage
}

% Header & footer (CQUT thesis specification §6, §7)
\newcommand{\cqut@headerleft}{\raisebox{-0.5pt}[0pt][0pt]{\cqutsongti\zihao{-5}\cqut@university\cqut@coursename\cqut@reportkind}}
\newcommand{\cqut@headerright}{\raisebox{-0.5pt}[0pt][0pt]{\cqutsongti\zihao{-5}\cqut@title}}

\fancypagestyle{cqut}{%
  \fancyhf{}
  \fancyhead[L]{\cqut@headerleft}
  \fancyhead[R]{\cqut@headerright}
  \renewcommand{\headrulewidth}{0.4pt}
  \fancyfoot[C]{\cqutsongti\zihao{-5}\thepage}
  \renewcommand{\footrulewidth}{0pt}
}
\fancypagestyle{plain}{%
  \fancyhf{}
  \fancyhead[L]{\cqut@headerleft}
  \fancyhead[R]{\cqut@headerright}
  \renewcommand{\headrulewidth}{0.4pt}
  \fancyfoot[C]{\cqutsongti\zihao{-5}\thepage}
  \renewcommand{\footrulewidth}{0pt}
}
\pagestyle{cqut}

% Section headings via native \ctexset (avoids titlesec conflict with ctex)
% Spec §6: Chapter 3号(16pt)黑体居中; Section 小3号(15pt)黑体;
% Subsection 4号(14pt)黑体; Subsubsection 小4号(12pt)黑体.
\ctexset{
  chapter = {
    name = {第,章},
    number = \arabic{chapter},
    tocline = \CTEXifname{\protect\numberline{\thechapter}}{}#2,
    format = \centering\cqutheiti\zihao{3},
    aftername = \quad,
    beforeskip = 0pt,
    afterskip = 18pt,
    fixskip = true,
    pagestyle = cqut
  },
  section = {
    format = \raggedright\cqutheiti\zihao{-3},
    aftername = \quad,
    beforeskip = 16pt,
    afterskip = 8pt,
    fixskip = true
  },
  subsection = {
    format = \raggedright\cqutheiti\zihao{4},
    aftername = \quad,
    beforeskip = 12pt,
    afterskip = 6pt,
    fixskip = true
  },
  subsubsection = {
    format = \raggedright\cqutheiti\zihao{-4},
    aftername = \quad,
    beforeskip = 8pt,
    afterskip = 4pt,
    fixskip = true
  },
  contentsname = {目\quad 录},
  bibname = {参考文献},
  appendix = {
    name = {附录,},
    number = \Alph{chapter}
  }
}

% Table of contents styling via titletoc (CQUT thesis specification §6, §9)
% Chapter label uses Times New Roman Arabic digits (1, 2, ...); appendix chapters
% use \addcontentsline so "附录1" aligns cleanly.
\titlecontents{chapter}[1.2em]{}
  {{\fontspec{Times New Roman}\contentslabel{1.2em}}\cqutheiti\zihao{-4}}
  {\cqutheiti\zihao{-4}}
  {\titlerule*[0.7pc]{.}\contentspage}
\titlecontents{section}[3.0em]
  {\cqutsongti\zihao{-4}}
  {\contentslabel{1.9em}}{}
  {\titlerule*[0.7pc]{.}\contentspage}
\titlecontents{subsection}[5.2em]
  {\cqutsongti\zihao{-4}}
  {\contentslabel{2.7em}}{}
  {\titlerule*[0.7pc]{.}\contentspage}
\newcommand{\cqutAppTocSection}{%
  \titlecontents{section}[4.2em]
    {\cqutsongti\zihao{-4}}
    {\contentslabel{3.0em}}{}
    {\titlerule*[0.7pc]{.}\contentspage}%
}

% Unnumbered front/back matter helpers
\newcommand{\frontmatterstart}{%
  \clearpage
  \pagestyle{cqut}
  \pagenumbering{Roman}
  \setcounter{page}{1}
}
\newcommand{\mainmatterstart}{%
  \clearpage
  \pagestyle{cqut}
  \pagenumbering{arabic}
  \setcounter{page}{1}
}
\newcommand{\cqut@displaytitle}[1]{%
  \noindent\makebox[\textwidth][c]{\cqutheiti\zihao{3}#1}\par
  \vspace{16pt}%
}
\renewcommand{\tableofcontents}{%
  \clearpage
  \thispagestyle{cqut}
  \cqut@displaytitle{目\quad 录}
  \begingroup
  \setstretch{1.25}
  \@starttoc{toc}
  \endgroup
}

% Counters & caption format (Spec §16, §17, §18)
% Formula: (1.1), Table: 表1-1, Figure: 图1.1
\counterwithin{equation}{chapter}
\counterwithin{table}{chapter}
\counterwithin{figure}{chapter}
\renewcommand{\theequation}{\thechapter.\arabic{equation}}
\renewcommand{\thetable}{\thechapter-\arabic{table}}
\renewcommand{\thefigure}{\thechapter.\arabic{figure}}

\DeclareCaptionFont{cqutcaption}{\cqutsongti\zihao{5}}
\DeclareCaptionLabelFormat{cqutlabel}{#1#2}
\captionsetup{
  font=cqutcaption,
  labelformat=cqutlabel,
  labelsep=space,
  justification=centering,
  skip=6pt
}
\captionsetup[table]{position=top}
\captionsetup[figure]{position=bottom}

% Native tabularray caption templates aligned with caption package styling
\DefTblrTemplate{caption-tag}{default}{\cqutsongti\zihao{5}表\thetable}
\DefTblrTemplate{caption-sep}{default}{\space}
\DefTblrTemplate{caption-text}{default}{\cqutsongti\zihao{5}\InsertTblrText{caption}}
\DefTblrTemplate{conthead-text}{default}{\cqutsongti\zihao{5}（续）}
\DefTblrTemplate{contfoot-text}{default}{\cqutsongti\zihao{-5}续下页}
\SetTblrStyle{caption}{font=\cqutsongti\zihao{5}}
\SetTblrStyle{contfoot}{font=\cqutsongti\zihao{-5}}

% Full-grid wireframe table styles matching the original docx tables
% (single solid borders + light gray header/key shading), keeping 5号 (10.5pt) Songti.
\NewTblrEnviron{formtblr}
\SetTblrInner[formtblr]{
  hlines = {0.4pt, black},
  vlines = {0.4pt, black},
  rowsep = 4pt,
  colsep = 4pt,
  cells = {font=\cqutsongti\zihao{5}\linespread{1.2}\selectfont, valign=m},
  column{1} = {bg=cqut@kvgray, font=\cqutsongti\zihao{5}\bfseries\linespread{1.2}\selectfont}
}

\NewTblrEnviron{datatblr}
\SetTblrInner[datatblr]{
  hlines = {0.4pt, black},
  vlines = {0.4pt, black},
  rowsep = 4pt,
  colsep = 2.8pt,
  cells = {font=\cqutsongti\zihao{5}\linespread{1.2}\selectfont, valign=m},
  row{1} = {bg=cqut@headgray, font=\cqutsongti\zihao{5}\bfseries\linespread{1.2}\selectfont, halign=c}
}

% Appendix handling strictly following CQUT thesis spec §20 (附录1, 附录2, ...)
% Uses \chapter* + \addcontentsline so TOC aligns cleanly like cqutthesis.cls.
\newcommand{\cqutappendix}{%
  \appendix
  \setcounter{chapter}{0}%
  \renewcommand{\thechapter}{\arabic{chapter}}%
  \renewcommand{\thesection}{附\arabic{chapter}.\arabic{section}}%
  \renewcommand{\thesubsection}{附\arabic{chapter}.\arabic{section}.\arabic{subsection}}%
  \renewcommand{\theequation}{附\arabic{chapter}.\arabic{equation}}%
  \renewcommand{\thetable}{附\arabic{chapter}-\arabic{table}}%
  \renewcommand{\thefigure}{附\arabic{chapter}.\arabic{figure}}%
  \ctexset{
    section = {
      format = \raggedright\cqutheiti\zihao{-3},
      aftername = \quad
    }
  }%
  \addtocontents{toc}{\protect\cqutAppTocSection}%
}
\newcommand{\appendixchapter}[1]{%
  \clearpage
  \refstepcounter{chapter}%
  \setcounter{section}{0}%
  \setcounter{subsection}{0}%
  \setcounter{table}{0}%
  \setcounter{figure}{0}%
  \setcounter{equation}{0}%
  \chapter*{\texorpdfstring{附录\arabic{chapter}\quad #1}{附录\arabic{chapter} #1}}%
  \addcontentsline{toc}{chapter}{\texorpdfstring{附录\arabic{chapter}\quad #1}{附录\arabic{chapter} #1}}%
}

% Numbered list styles matching spec §10 (1、 and （1）)
\newlist{cqutitems}{enumerate}{2}
\setlist[cqutitems,1]{label=\arabic*、,leftmargin=2em,itemindent=0pt,topsep=2pt,itemsep=1pt,parsep=0pt}
\setlist[cqutitems,2]{label=（\arabic*）,leftmargin=2em,itemindent=0pt,topsep=2pt,itemsep=1pt,parsep=0pt}

% Helper symbols (avoids missing Unicode glyphs)
\newcommand{\cbox}{\ensuremath{\square}}
\newcommand{\cboxchecked}{\rlap{\raisebox{0.1ex}{\hspace{0.12em}\scriptsize$\checkmark$}}\ensuremath{\square}}
\newcommand{\blankline}[1][3em]{\underline{\hspace{#1}}}

% Draft vs final hints & placeholders
\newcommand{\fillhint}[1]{%
  \ifcqutdraft
    \par\noindent{\setstretch{1.25}\cqutkaiti\zihao{5}\color{cqut@hintgray}#1\par}\vspace{3pt}%
  \fi
}
\newcommand{\chapterhint}[1]{%
  \ifcqutdraft
    \vspace{-8pt}%
    \noindent{\setstretch{1.25}\cqutkaiti\zihao{5}\color{cqut@hintgray}#1\par}%
    \vspace{8pt}%
  \fi
}
\newcommand{\imgplaceholder}[2][3.6cm]{%
  \ifcqutdraft
    \begin{tcolorbox}[
      enhanced,
      colback=cqut@placeholderbg,
      colframe=cqut@border,
      boxrule=0.6pt,
      arc=2pt,
      borderline={0.6pt}{0pt}{cqut@border,dashed},
      height=#1,
      valign=center,
      halign=center,
      top=4pt,bottom=4pt,left=8pt,right=8pt,
      before skip=6pt,after skip=4pt
    ]
      {\cqutkaiti\zihao{5}\color{cqut@hintgray}\setstretch{1.25}#2}
    \end{tcolorbox}%
  \else
    \ClassWarning{cqutoscourse}{Unreplaced image placeholder in final mode: #2}%
  \fi
}

% Code & raw log environments (tcolorbox + listings; works cleanly under Tectonic)
\lstdefinestyle{cqutcode}{%
  basicstyle=\cqutCodeFontSize\ttfamily,
  commentstyle=\color{cqut@comment},
  keywordstyle=\color{cqut@keyword}\bfseries,
  stringstyle=\color{cqut@string},
  numbers=none,
  breaklines=true,
  breakatwhitespace=false,
  showstringspaces=false,
  columns=fullflexible,
  keepspaces=true,
  tabsize=4,
  extendedchars=false,
  frame=none,
  aboveskip=0pt,
  belowskip=0pt
}
\lstdefinestyle{cqutlog}{%
  basicstyle=\fontsize{8.5pt}{12pt}\selectfont\ttfamily,
  numbers=none,
  breaklines=true,
  breakatwhitespace=false,
  showstringspaces=false,
  columns=fullflexible,
  keepspaces=true,
  extendedchars=false,
  frame=none,
  aboveskip=0pt,
  belowskip=0pt
}

\newtcblisting{codebox}[4][C]{%
  enhanced,
  breakable,
  listing only,
  listing options={style=cqutcode,language=#1},
  colback=cqut@codebg,
  colframe=cqut@codeframe,
  colbacktitle=cqut@codetitle,
  coltitle=black,
  boxrule=0.5pt,
  arc=2pt,
  left=6pt,right=6pt,top=4pt,bottom=4pt,
  toptitle=3pt,bottomtitle=3pt,
  fonttitle=\cqutsongti\zihao{-5},
  title={文件：#2 \hfill 行号：#3 \hfill commit：#4},
  before skip=6pt,
  after skip=6pt
}

\newtcblisting{logbox}[1][原始日志]{%
  enhanced,
  breakable,
  listing only,
  listing options={style=cqutlog},
  colback=cqut@codebg,
  colframe=cqut@codeframe,
  colbacktitle=cqut@codetitle,
  coltitle=black,
  boxrule=0.5pt,
  arc=2pt,
  left=6pt,right=6pt,top=4pt,bottom=4pt,
  toptitle=3pt,bottomtitle=3pt,
  fonttitle=\cqutsongti\zihao{-5},
  title={#1},
  before skip=6pt,
  after skip=6pt
}

% Bibliography formatting (CQUT thesis specification §6, §19)
% gbt7714 automatically selects gbt7714-numerical.bst, so do not call \bibliographystyle again.
\setlength{\bibsep}{0pt}
\renewcommand{\bibfont}{\cqutsongti\zihao{-4}\setstretch{1.5}}
\newcommand{\printreferences}[1]{%
  \clearpage
  \phantomsection
  \addcontentsline{toc}{chapter}{参考文献}
  \bibliography{#1}
}

% Reusable semantic macro for unnumbered heading on member pages
\newcommand{\memberpagetitle}[1]{%
  \clearpage
  \noindent{\cqutheiti\zihao{4}#1\par}
  \vspace{6pt}
}

% Reusable fault reproduction card macro (2-col 9-row form matching docx §2.3)
% Usage: \faultrecordcard[label]{caption}{f1}{f2}{f3}{f4}{f5}{f6}{f7}{f8}{f9}
\newcommand{\cqut@faultrows}[9]{%
  故障编号与对应场景 & #1 \\
  构造手段 & #2 \\
  代码修改（文件/函数/行号/commit ID） & #3 \\
  复现环境与前置条件 & #4 \\
  复现步骤（可被他人照做） & #5 \\
  观察到的现象 & #6 \\
  实测数据（指标/数值/单位/样本量/采集时间） & #7 \\
  证据（截图/日志/工具记录编号） & #8 \\
  复现稳定性与备注 & #9 \\
}
\newcommand{\faultrecordtable}[2]{%
  \begin{table}[htbp]
    \centering
    \caption{#1}
    \begin{tblr}{
      colspec = {Q[l,m,4.3cm] X[l,m]},
      hlines = {0.4pt, black},
      vlines = {0.4pt, black},
      rowsep = 5pt,
      colsep = 4pt,
      rows = {ht=1.05cm},
      cells = {font=\cqutsongti\zihao{5}\linespread{1.2}\selectfont, valign=m},
      column{1} = {bg=cqut@kvgray, font=\cqutsongti\zihao{5}\bfseries\linespread{1.2}\selectfont}
    }
      #2
    \end{tblr}
  \end{table}
}

\makeatother
\endinput
