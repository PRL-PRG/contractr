## The "record" mode (`contractr.tyr.mode`), the limits on list types
## (`contractr.tyr.widen_lists`), and the monitoring of functions that
## contractr itself calls (base).

## Monitors the local function `fun` as `pkg::name`, declared with `sig`.
tyr_monitor_local <- function(fun, name, sig, pkg = "localpkg") {
    decl <- tempfile(fileext = ".tyr")
    writeLines(sprintf("#| %s::%s : %s", pkg, name, sig), decl)
    contractr:::tyr_import_calls(pkg, decl)
    env <- new.env()
    assign(name, fun, envir = env)
    contractr:::tyr_inject_call(fun, name, pkg, env)
    fun
}

## Runs `expr` in the "record" mode and returns the recorded rows.
tyr_record_rows <- function(expr) {
    old <- options(contractr.tyr.mode = "record")
    on.exit({
        options(old)
        contractr:::tyr_configure()
    })
    contractr:::tyr_configure()
    clear_contracts()
    force(expr)
    rows <- get_contracts()
    clear_contracts()
    rows
}

test_that("the record mode gives a row per argument and the result, with a count", {
    tc <- tyr_fixture()
    rows <- tyr_record_rows({
        options(tyrcalls.ret = TRUE)
        for (i in 1:3) tc$r_def(1L)
        tc$r_unused(1L, 2L)
    })
    expect_true("n" %in% names(rows))
    def <- rows[rows$function_name == "r_def", ]
    expect_equal(def$parameter_position, c(0L, 1L, -1L))
    expect_equal(def$parameter_name, c("x", "y", ""))
    expect_equal(def$actual_type, c(tyr_infer_type(1L), "absent", tyr_infer_type(TRUE)))
    expect_equal(def$n, c(3, 3, 3))
    ## `x` is not forced: no row.
    unused <- rows[rows$function_name == "r_unused", ]
    expect_equal(unused$parameter_position, c(1L, -1L))
    expect_true(all(is.na(rows$verdict)))
})

test_that("the record mode gives one row for `...`", {
    tc <- tyr_fixture()
    rows <- tyr_record_rows({
        options(tyrcalls.ret = 1L)
        tc$d_all(1L, 2, 3)
        tc$d_all(1L)
    })
    dots <- rows[rows$function_name == "d_all" & rows$parameter_name == "...", ]
    expect_equal(dots$parameter_position, c(1L, 1L))
    expect_equal(dots$actual_type, c("null", "absent"))
})

test_that("a call that does not return has no result row", {
    tc <- tyr_fixture()
    rows <- tyr_record_rows(try(tc$r_err(1L), silent = TRUE))
    err <- rows[rows$function_name == "r_err", ]
    expect_equal(err$parameter_position, 0L)
})

test_that("the check mode has no count column", {
    rows <- get_contracts()
    expect_false("n" %in% names(rows))
})

test_that("capture_contracts() keeps the recorded calls apart", {
    tc <- tyr_fixture()
    rows <- tyr_record_rows({
        options(tyrcalls.ret = TRUE)
        tc$r_def(1L)
        inner <- capture_contracts(tc$r_def(1L))$contracts
        expect_equal(inner$n, c(1, 1, 1))
    })
    expect_equal(rows$n[rows$function_name == "r_def"], c(1, 1, 1))
})

test_that("the on.exit() calls of a monitored function keep their meaning", {
    log <- character(0)
    f <- function(x) {
        on.exit(log <<- c(log, "first"))
        on.exit()                                  # removes "first"
        on.exit(log <<- c(log, "second"), add = TRUE)
        x
    }
    tyr_monitor_local(f, "f", "(x: any) -> any")
    rows <- tyr_record_rows(f(1))
    expect_equal(log, "second")
    expect_equal(rows$parameter_position, c(0L, -1L))
})

test_that("the body of a monitored function deparses to code that parses", {
    g <- function(x) x
    tyr_monitor_local(g, "g", "(x: any) -> any")
    expect_silent(parse(text = deparse(g)))
})

test_that("widen_lists limits the type of a large list", {
    big <- as.list(seq_len(60))
    names(big) <- paste0("f", seq_len(60))
    old <- options(contractr.tyr.widen_lists = TRUE)
    on.exit({
        options(old)
        contractr:::tyr_configure()
    })
    contractr:::tyr_configure()
    widened <- tyr_infer_type(big)
    expect_false(grepl("f51", widened, fixed = TRUE))
    expect_match(widened, "any }", fixed = TRUE)
    options(contractr.tyr.widen_lists = FALSE)
    contractr:::tyr_configure()
    expect_match(tyr_infer_type(big), "f60", fixed = TRUE)
})

test_that("base can be monitored, with the functions that contractr calls", {
    skip_if_not_installed("callr")
    decl <- tempfile(fileext = ".tyr")
    writeLines(c(
        "#| base::paste0 : (...: any, collapse: any?, recycle0: any?) -> any",
        "#| base::identical : (x: any, y: any, ...: any) -> any",
        "#| base::environment : (fun: any?) -> any",
        "#| base::new.env : (hash: any?, parent: any?, size: any?) -> any",
        "#| base::get0 : (x: any, envir: any?, mode: any?, inherits: any?, ifnotfound: any?) -> any",
        "#| base::returnValue : (default: any?) -> any",
        "#| base::sys.function : (which: any?) -> any",
        "#| base::sys.parent : (n: any?) -> any",
        "#| base::sys.calls : () -> any",
        "#| base::formals : (fun: any?, envir: any?) -> any",
        "#| base::ifelse : (test: any, yes: any, no: any) -> any",
        "#| base::which : (x: any, arr.ind: any?, useNames: any?) -> any",
        "#| base::match : (x: any, table: any, nomatch: any?, incomparables: any?) -> any",
        "#| base::Recall : (...: any) -> any"),
        decl)
    rows <- callr::r(function(decl) {
        library(contractr)
        options(contractr.tyr.mode = "record")
        insert_tyr_contract("base", decl)
        clear_contracts()
        paste0("a", "b")
        identical(1, 1)
        paste0("a", "b")
        ## A forced promise can hold its value unboxed (R >= 4.5).
        fib <- function(n) if (n <= 2) 1 else Recall(n - 1) + Recall(n - 2)
        stopifnot(fib(10) == 55)
        get_contracts()
    }, args = list(decl = decl), libpath = .libPaths())
    expect_setequal(unique(rows$function_name), c("paste0", "identical", "Recall"))
    expect_equal(rows$n[rows$function_name == "Recall" & rows$parameter_position == -1L], 108)
    expect_equal(rows$n[rows$function_name == "paste0" & rows$parameter_position == -1L], 2)
})
